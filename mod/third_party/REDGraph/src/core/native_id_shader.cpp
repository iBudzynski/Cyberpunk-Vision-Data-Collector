#include <Windows.h>
#include <objidl.h>
#include <dxcapi.h>

#include "core/native_id_shader.hpp"
#include "rg_host.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#pragma comment(lib, "Advapi32.lib")

namespace core::native_id_shader {
namespace {

using Microsoft::WRL::ComPtr;
using Text = std::string_view;
using Fields = std::vector<Text>;

constexpr char kSemantic[] = "CVDC_NPC_LABEL";
constexpr UINT kRows = 32;
constexpr size_t kMaxBytecode = 256 * 1024;
constexpr size_t kMaxDisassembly = 2 * 1024 * 1024;
constexpr size_t kMissing = size_t(-1);
constexpr uint32_t kRawOrStructuredBuffers = 0x10;
constexpr uint32_t kWaveOperations = 1u << 19;

uint32_t read32(const uint8_t* bytes) {
  uint32_t value;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}

bool signedContainer(const uint8_t* bytes, size_t size) {
  return bytes && size >= 32 && !std::memcmp(bytes, "DXBC", 4) &&
         std::any_of(bytes + 4, bytes + 20, [](uint8_t b) { return b != 0; }) &&
         read32(bytes + 24) == size;
}

bool supportedContainer(D3D12_SHADER_BYTECODE code, bool vertex) {
  const auto* bytes = static_cast<const uint8_t*>(code.pShaderBytecode);
  const size_t size = code.BytecodeLength;
  if (size > kMaxBytecode || !signedContainer(bytes, size))
    return false;
  const uint32_t count = read32(bytes + 28);
  if (count < 6 || count > 7 || size < 32 + 4 * count)
    return false;
  constexpr std::array<Text, 7> parts{"SFI0", "ISG1", "OSG1", "PSV0", "HASH", "DXIL", "STAT"};
  uint32_t seen = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t offset = read32(bytes + 32 + i * 4);
    if (offset < 32 + 4 * count || offset > size - 8)
      return false;
    const Text name(reinterpret_cast<const char*>(bytes + offset), 4);
    const uint32_t length = read32(bytes + offset + 4);
    const auto part = std::find(parts.begin(), parts.end(), name);
    if (part == parts.end() || length > size - offset - 8)
      return false;
    const uint32_t bit = 1u << (part - parts.begin());
    if (seen & bit)
      return false;
    seen |= bit;
    if (name == "DXIL" && (length < 24 || read32(bytes + offset + 8) != (vertex ? 0x10060u : 0x60u)))
      return false;
  }
  // An embedded root signature or other unknown container contract needs its
  // own qualification. The original PSO supplies the root signature here.
  return (seen & 0x3f) == 0x3f;
}

bool noInstanceId(D3D12_SHADER_BYTECODE code) {
  const auto* bytes = static_cast<const uint8_t*>(code.pShaderBytecode);
  const size_t size = code.BytecodeLength;
  if (size > kMaxBytecode || !signedContainer(bytes, size)) return false;
  const uint32_t count = read32(bytes + 28);
  if (!count || count > 32 || size < 32 + 4 * count) return false;
  bool found = false;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t offset = read32(bytes + 32 + i * 4);
    if (offset < 32 + 4 * count || offset > size - 8) return false;
    const uint32_t length = read32(bytes + offset + 4);
    if (length > size - offset - 8) return false;
    const bool extended = !std::memcmp(bytes + offset, "ISG1", 4);
    if (!extended && std::memcmp(bytes + offset, "ISGN", 4)) continue;
    if (found || length < 8) return false;
    found = true;
    const auto* signature = bytes + offset + 8;
    const uint32_t elements = read32(signature), begin = read32(signature + 4);
    const uint32_t stride = extended ? 32 : 24;
    if (begin != 8 || elements > 4 * kRows || elements > (length - begin) / stride) return false;
    const uint32_t namesBegin = begin + elements * stride;
    for (uint32_t j = 0; j < elements; ++j) {
      const auto* element = signature + begin + j * stride + (extended ? 4 : 0);
      const uint32_t name = read32(element), systemValue = read32(element + 8);
      constexpr char instance[] = "SV_InstanceID";
      if (name < namesBegin || name >= length || systemValue == D3D_NAME_INSTANCE_ID) return false;
      const auto* semantic = reinterpret_cast<const char*>(signature + name);
      const auto* end = static_cast<const char*>(std::memchr(semantic, 0, length - name));
      if (!end || (end - semantic == sizeof(instance) - 1 && !_strnicmp(semantic, instance, sizeof(instance) - 1)))
        return false;
    }
  }
  return found;
}

bool splitIaSafe(const D3D12_INPUT_LAYOUT_DESC& input) {
  if (!input.pInputElementDescs || !input.NumElements ||
      input.NumElements > D3D12_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT) return false;
  std::array<int, D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> classes;
  classes.fill(-1);
  for (UINT i = 0; i < input.NumElements; ++i) {
    const auto& e = input.pInputElementDescs[i];
    if (e.InputSlot >= classes.size() ||
        (e.InputSlotClass != D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA &&
         e.InputSlotClass != D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA) ||
        e.InstanceDataStepRate != (e.InputSlotClass == D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA ? 1u : 0u))
      return false;
    auto& classification = classes[e.InputSlot];
    if (classification != -1 && classification != int(e.InputSlotClass)) return false;
    classification = int(e.InputSlotClass);
  }
  return true;
}

DxcCreateInstanceProc loadDxcFrom(const std::filesystem::path& directory) {
  constexpr DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
  if (directory.empty() || !directory.is_absolute())
    return nullptr;
  const HMODULE dxil = LoadLibraryExW((directory / L"dxil.dll").c_str(), nullptr, flags);
  if (!dxil)
    return nullptr;
  const HMODULE dxc = LoadLibraryExW((directory / L"dxcompiler.dll").c_str(), nullptr, flags);
  const auto create = dxc ? reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(dxc, "DxcCreateInstance")) : nullptr;
  if (create)
    return create;  // Pin the pair for the host lifetime, including all worker calls.
  if (dxc)
    FreeLibrary(dxc);
  FreeLibrary(dxil);
  return nullptr;
}

DxcCreateInstanceProc findDxc() {
  HMODULE self = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&findDxc), &self)) {
    wchar_t path[1024]{};
    const DWORD length = GetModuleFileNameW(self, path, static_cast<DWORD>(std::size(path)));
    if (length && length < std::size(path))
      if (const auto local = loadDxcFrom(std::filesystem::path(path).parent_path()))
        return local;
  }
  wchar_t sdk[1024]{};
  DWORD bytes = sizeof(sdk);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Microsoft\Windows Kits\Installed Roots)", L"KitsRoot10",
                   RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, sdk, &bytes) != ERROR_SUCCESS)
    return nullptr;
  return loadDxcFrom(std::filesystem::path(sdk) / L"bin" / L"10.0.26100.0" / L"x64");
}

struct Dxc {
  ComPtr<IDxcCompiler3> compiler;
  ComPtr<IDxcUtils> utils;
  ComPtr<IDxcAssembler> assembler;
  ComPtr<IDxcValidator> validator;

  bool initialize(bool rewrite = true) {
    static const auto create = findDxc();
    return create &&
           SUCCEEDED(create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler))) &&
           (!rewrite || (SUCCEEDED(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils))) &&
           SUCCEEDED(create(CLSID_DxcAssembler, IID_PPV_ARGS(&assembler))) &&
           SUCCEEDED(create(CLSID_DxcValidator, IID_PPV_ARGS(&validator)))));
  }

  bool disassemble(D3D12_SHADER_BYTECODE code, ComPtr<IDxcBlobUtf8>& text) const {
    const DxcBuffer buffer{code.pShaderBytecode, code.BytecodeLength, 0};
    ComPtr<IDxcResult> result;
    HRESULT status = E_FAIL;
    return SUCCEEDED(compiler->Disassemble(&buffer, IID_PPV_ARGS(&result))) && result &&
           SUCCEEDED(result->GetStatus(&status)) && SUCCEEDED(status) &&
           SUCCEEDED(result->GetOutput(DXC_OUT_DISASSEMBLY, IID_PPV_ARGS(&text), nullptr)) && text &&
           text->GetStringLength() <= kMaxDisassembly;
  }

  bool assemble(const std::string& ir, ComPtr<IDxcBlob>& binary) const {
    ComPtr<IDxcBlobEncoding> source;
    ComPtr<IDxcOperationResult> assembled, validated;
    HRESULT status = E_FAIL;
    return SUCCEEDED(utils->CreateBlob(ir.data(), static_cast<UINT>(ir.size()), DXC_CP_UTF8, &source)) && source &&
           SUCCEEDED(assembler->AssembleToContainer(source.Get(), &assembled)) && assembled &&
           SUCCEEDED(assembled->GetStatus(&status)) && SUCCEEDED(status) &&
           SUCCEEDED(assembled->GetResult(&binary)) && binary &&
           SUCCEEDED(validator->Validate(binary.Get(), DxcValidatorFlags_InPlaceEdit, &validated)) && validated &&
           SUCCEEDED(validated->GetStatus(&status)) && SUCCEEDED(status) &&
           signedContainer(static_cast<const uint8_t*>(binary->GetBufferPointer()), binary->GetBufferSize());
  }
};

Text trim(Text text) {
  const size_t first = text.find_first_not_of(" \t\r");
  return first == Text::npos ? Text{} : text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

template<typename Int>
bool readInt(Text text, Int& value) {
  if (text.empty())
    return false;
  const char* end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, value);
  return parsed.ec == std::errc{} && parsed.ptr == end;
}

template<typename Int>
bool readField(Text text, Text prefix, Int& value) {
  return text.starts_with(prefix) && readInt(text.substr(prefix.size()), value);
}

Fields split(Text text, char delimiter) {
  Fields fields;
  while (!text.empty()) {
    const size_t end = text.find(delimiter);
    fields.push_back(trim(text.substr(0, end)));
    if (end == Text::npos)
      break;
    text.remove_prefix(end + 1);
  }
  return fields;
}

Fields tuple(Text text) {
  if (!text.starts_with("!{") || !text.ends_with('}'))
    return {};
  return split(text.substr(2, text.size() - 3), ',');
}

Text operand(Text definition) {
  const auto separator = definition.find(" = ");
  return separator == Text::npos ? Text{} : definition.substr(separator + 3);
}

bool isWaveBitOrCall(Text line, unsigned& result) {
  const auto assignment = line.find(" = ");
  unsigned ssa;
  if (assignment == Text::npos || !readField(line.substr(0, assignment), "%", result))
    return false;
  const Text call = line.substr(assignment + 3);
  constexpr Text prefix = "call i32 @dx.op.waveActiveBit.i32(";
  if (!call.starts_with(prefix) || !call.ends_with(')'))
    return false;
  const auto args = split(call.substr(prefix.size(), call.size() - prefix.size() - 1), ',');
  return args.size() == 3 && args[0] == "i32 120" &&
         readField(args[1], "i32 %", ssa) && args[2] == "i8 1";
}

// Transparent coverage replay permits these wave operations solely when the
// original shader cannot reach a discard from any of them. Their colour
// results are deliberately not used to establish visibility in the clone.
uint32_t transparentWaveCallKind(Text line) {
  unsigned value;
  if (isWaveBitOrCall(line, value)) return 1;
  const auto assignment = line.find(" = ");
  if (assignment == Text::npos || !readField(line.substr(0, assignment), "%", value)) return 0;
  const auto call = line.substr(assignment + 3);
  constexpr Text any = "call i1 @dx.op.waveAnyTrue(i32 113, i1 %";
  constexpr Text first = "call float @dx.op.waveReadLaneFirst.f32(i32 118, float %";
  if (!call.ends_with(')')) return 0;
  const auto args = call.substr(0, call.size() - 1);
  if (readField(args, any, value)) return 2;
  if (readField(args, first, value)) return 4;
  return 0;
}

uint32_t transparentWaveDeclarationKind(Text line) {
  constexpr Text declarations[]{"declare i32 @dx.op.waveActiveBit.i32(i32, i32, i8)",
      "declare i1 @dx.op.waveAnyTrue(i32, i1)", "declare float @dx.op.waveReadLaneFirst.f32(i32, float)"};
  for (uint32_t i = 0; i < std::size(declarations); ++i) {
    const auto prefix = declarations[i];
    unsigned attributes;
    if (line.starts_with(prefix) && (line.size() == prefix.size() ||
        readField(line.substr(prefix.size()), " #", attributes))) return 1u << i;
  }
  return 0;
}

struct Signature {
  size_t list = kMissing;
  UINT elements = 0, rows = 0;
  size_t position = kMissing;
  UINT positionElement = UINT_MAX, positionRow = UINT_MAX, depthElement = UINT_MAX;
  uint32_t colorMask = 0;
  bool samplePosition = false, depthLessEqual = false, clipDistance = false;
  bool instanceId = false, replayPixelInputs = true;
};

class Module {
 public:
  bool inspect(IDxcBlobUtf8* text, bool vertex, UINT targets, bool materialOutputs = false,
               bool transparentCoverage = false);
  std::string rewrite(bool vertex, UINT linkRow, UINT target);
  UINT linkRows(bool vertex) const { return vertex ? output.rows : input.rows; }
  bool hasConservativeDepth() const { return output.depthLessEqual; }
  bool hasClipDistance() const { return output.clipDistance; }
  bool hasVertexPosition() const { return output.position != kMissing; }
  bool hasInstanceId() const { return input.instanceId; }
  uint32_t colorMask() const { return output.colorMask; }
  uint32_t materialRegisterMask() const { return materialReads; }
  bool hasReplayPixelInputs() const { return input.replayPixelInputs; }
  bool hasWaveDiscard() const { return waveDiscard; }
  bool hasWaveOnly() const { return waveOperation && !discardCalls; }
  bool hasIndependentWaveCoverage() const { return independentWaveCoverage; }
  bool hasVerifiedWaveOverlay() const { return verifiedWaveOverlay; }
  bool hasSolidHairCoverage() const { return solidHairCoverage; }
  unsigned discardCount() const { return discardCalls; }

 private:
  size_t node(Text reference) const;
  Fields named(Text name) const;
  bool signature(Text reference, bool colours, UINT targets, Signature& out, bool allowSamplePosition = false,
                 bool materialOutputs = false) const;
  bool viewDependencies();
  bool updateDependencies(UINT inputScalar, UINT outputScalar, bool vertex);
  bool usePositionDepth();
  bool createOutputSignature();
  bool verifyConservativeDepth(bool requireDominance) const;
  bool waveCoverageIndependent(unsigned result) const;
  struct Block {
    unsigned id;
    size_t begin, end;
    std::vector<unsigned> successors;
    bool terminated = false;
  };
  bool controlFlow(std::vector<Block>& blocks) const;
  bool depthStoreDominatesReturn(size_t storeLine) const;
  bool discardCanFollowWave(size_t waveLine) const;
  void materialRegisterReads(Text resources);
  void append(Signature& sig, UINT row, UINT semanticIndex, bool varying, bool colour, UINT components = 1);

  std::vector<std::string> lines;
  std::unordered_map<unsigned, size_t> nodes;
  unsigned nextMetadata = 0;
  size_t returnLine = kMissing, declarationLine = kMissing, viewLine = kMissing, signatureLine = kMissing;
  bool declaresLoad = false, declaresFloatLoad = false, declaresStore = false, waveDiscard = false, waveOperation = false;
  bool solidHairCoverage = false;
  bool independentWaveCoverage = false, verifiedWaveOverlay = false;
  unsigned discardCalls = 0;
  uint32_t materialReads = 0;
  Signature input, output;
  std::vector<uint32_t> dependencies;
};

size_t Module::node(Text reference) const {
  unsigned id;
  if (!readField(reference, "!", id))
    return kMissing;
  const auto it = nodes.find(id);
  return it == nodes.end() ? kMissing : it->second;
}

Fields Module::named(Text name) const {
  const auto found = std::find_if(lines.begin(), lines.end(), [&](Text line) { return line.starts_with(name); });
  return found == lines.end() ? Fields{} : tuple(operand(*found));
}

bool Module::signature(Text reference, bool colours, UINT targets, Signature& out, bool allowSamplePosition,
                       bool materialOutputs) const {
  out.list = node(reference);
  if (out.list == kMissing)
    return false;
  const auto refs = tuple(operand(lines[out.list]));
  if (refs.empty() || refs.size() > kRows ||
      (colours && (materialOutputs ? refs.size() > targets + 1 : refs.size() != targets && refs.size() != targets + 1)))
    return false;
  std::array<unsigned, kRows> used{};
  for (Text ref : refs) {
    const size_t index = node(ref);
    if (index == kMissing)
      return false;
    const auto fields = tuple(operand(lines[index]));
    UINT element, kind, component, interpolation, count, cols, row, col;
    if (fields.size() != 11 || !readField(fields[0], "i32 ", element) || element != out.elements ||
        fields[1].size() < 4 || !fields[1].starts_with("!\"") || !fields[1].ends_with('"') ||
        !readField(fields[2], "i8 ", component) || !readField(fields[3], "i8 ", kind) ||
        !readField(fields[5], "i8 ", interpolation) ||
        !readField(fields[6], "i32 ", count) || !count ||
        !readField(fields[7], "i8 ", cols) || !cols || cols > 4)
      return false;
    const auto semantic = fields[1].substr(2, fields[1].size() - 3);
    constexpr Text instanceId = "SV_InstanceID";
    out.instanceId |= kind == 2 || (semantic.size() == instanceId.size() &&
                                    !_strnicmp(semantic.data(),instanceId.data(),semantic.size()));
    // For a split draw, only ordinary interpolants, raster position and
    // front-face status have been qualified as replay pixel inputs.
    out.replayPixelInputs &= kind == 0 || kind == 3 || kind == 13;
    if (colours && semantic == "SV_DepthLessEqual") {
      const auto semanticNode = node(fields[4]);
      if ((targets != 3 && targets != 4 && !(materialOutputs && targets == 1)) || element != targets || refs.size() != targets + 1 ||
          kind != 18 || component != 9 || interpolation != 0 || count != 1 || cols != 1 ||
          fields[8] != "i32 -1" || fields[9] != "i8 -1" || semanticNode == kMissing ||
          tuple(operand(lines[semanticNode])) != Fields{"i32 0"})
        return false;
      // Conservative depth has a signature element ID but no packed output row.
      ++out.elements;
      out.depthLessEqual = true;
      out.depthElement = element;
      continue;
    }
    if (!readField(fields[8], "i32 ", row) || row >= kRows || count > kRows - row ||
        !readField(fields[9], "i8 ", col) || col > 4 - cols)
      return false;
    if (interpolation > 5) {
      const auto semanticNode = node(fields[4]);
      if (!allowSamplePosition || interpolation != 7 || semantic != "SV_Position" ||
          element != 0 || kind != 3 || component != 9 || count != 1 || cols != 4 || row != 0 || col != 0 ||
          semanticNode == kMissing || tuple(operand(lines[semanticNode])) != Fields{"i32 0"})
        return false;
      out.samplePosition = true;
    }
    if (semantic.size() == std::size(kSemantic) - 1 && !_strnicmp(semantic.data(), kSemantic, semantic.size()))
      return false;
    if (semantic == "SV_Position") {
      const auto semanticNode = node(fields[4]);
      if (out.position != kMissing || kind != 3 || component != 9 || count != 1 || cols != 4 || col != 0 ||
          semanticNode == kMissing || tuple(operand(lines[semanticNode])) != Fields{"i32 0"})
        return false;
      out.position = index;
      out.positionElement = element;
      out.positionRow = row;
    }
    if (colours) {
      const size_t semanticNode = node(fields[4]);
      unsigned target;
      if (row >= targets || semantic != "SV_Target" || kind != 16 || component != 9 || count != 1 || cols != 4 ||
          (!materialOutputs && row != element) || col != 0 || semanticNode == kMissing || (out.colorMask & (1u<<row)))
        return false;
      const auto indices = tuple(operand(lines[semanticNode]));
      if (indices.size() != 1 || !readField(indices[0], "i32 ", target) || target != row)
        return false;
      out.colorMask |= 1u<<row;
    }
    const unsigned mask = ((1u << cols) - 1) << col;
    for (UINT i = row; i < row + count; ++i) {
      if (used[i] & mask)
        return false;
      used[i] |= mask;
    }
    if (semantic == "SV_ClipDistance" && kind == 6 && component == 9 && count == 1 && cols == 1)
      out.clipDistance = true;
    ++out.elements;
    out.rows = (std::max)(out.rows, row + count);
  }
  // An original-shader replay needs no extra input or output register. ID
  // instrumentation separately checks that there is room for its new data.
  return out.rows <= kRows;
}

bool Module::viewDependencies() {
  const auto namedView = named("!dx.viewIdState = ");
  if (namedView.size() != 1 || (viewLine = node(namedView[0])) == kMissing)
    return false;
  const Text value = operand(lines[viewLine]);
  const size_t bracket = value.find(" x i32] [");
  size_t count;
  if (!value.starts_with("!{[") || !value.ends_with("]}") || bracket == Text::npos ||
      !readInt(value.substr(3, bracket - 3), count) || count > 2 + 4 * kRows * (kRows / 8))
    return false;
  constexpr size_t prefixSize = Text(" x i32] [").size();
  const auto fields = split(value.substr(bracket + prefixSize, value.size() - bracket - prefixSize - 2), ',');
  if (fields.size() != count || count < 2)
    return false;
  for (Text field : fields) {
    int64_t number;
    if (!readField(field, "i32 ", number) || number < INT32_MIN || number > UINT32_MAX)
      return false;
    dependencies.push_back(static_cast<uint32_t>(number));
  }
  return dependencies[0] <= 4 * input.rows && dependencies[1] <= 4 * output.rows &&
         count == 2 + dependencies[0] * ((dependencies[1] + 31) / 32);
}

void Module::materialRegisterReads(Text resources) {
  const auto list = node(resources);
  if (list == kMissing) return;
  const auto refs = tuple(operand(lines[list]));
  // Only direct reads of a single, statically bound, space-zero SRV are
  // reported. Absence of a bit makes no claim about indirect shader reads.
  constexpr std::array<UINT,5> wanted{8,10,33,74,67};
  std::unordered_map<unsigned,UINT> registers;
  for (const auto ref:refs) {
    const auto index=node(ref);
    if (index==kMissing) continue;
    const auto fields=tuple(operand(lines[index]));
    unsigned id,space,reg,count;
    // The resource type can itself contain commas; the six scalar/metadata
    // fields at the end of the SM6 SRV record are fixed.
    if (fields.size()<9 || !readField(fields[0],"i32 ",id) ||
        !readField(fields[fields.size()-6],"i32 ",space) ||
        !readField(fields[fields.size()-5],"i32 ",reg) ||
        !readField(fields[fields.size()-4],"i32 ",count) || space || count!=1 ||
        std::find(wanted.begin(),wanted.end(),reg)==wanted.end()) continue;
    if (!registers.emplace(id,reg).second) return;
  }
  std::unordered_map<unsigned,UINT> handles;
  constexpr Text create=" = call %dx.types.Handle @dx.op.createHandle(";
  for (Text line:lines) {
    line=trim(line.substr(0,line.find(';')));
    const auto pos=line.find(create);
    unsigned value,id,reg;
    if (pos==Text::npos || !line.ends_with(')') || !readField(line.substr(0,pos),"%",value)) continue;
    const auto args=split(line.substr(pos+create.size(),line.size()-pos-create.size()-1),',');
    if (args.size()!=5 || args[0]!="i32 57" || args[1]!="i8 0" ||
        !readField(args[2],"i32 ",id) || !readField(args[3],"i32 ",reg)) continue;
    const auto found=registers.find(id);
    if (found!=registers.end() && found->second==reg && !handles.emplace(value,reg).second) return;
  }
  constexpr std::array<Text,7> operations{"textureLoad", "sample", "sampleBias", "sampleLevel", "sampleGrad", "sampleCmpLevelZero", "textureGather"};
  for (Text line:lines) {
    line=trim(line.substr(0,line.find(';')));
    if (!line.starts_with('%') || line.find(" = call ")==Text::npos) continue;
    const auto operation=line.find("@dx.op.");
    if (operation==Text::npos) continue;
    const auto nameStart=operation+Text("@dx.op.").size();
    const auto nameEnd=line.find('.',nameStart);
    if(nameEnd==Text::npos || std::find(operations.begin(),operations.end(),line.substr(nameStart,nameEnd-nameStart))==operations.end())continue;
    const auto begin=line.find('(',nameEnd);
    if (begin==Text::npos || !line.ends_with(')')) continue;
    const auto args=split(line.substr(begin+1,line.size()-begin-2),',');
    unsigned handle;
    if (args.size()<2 || !readField(args[1],"%dx.types.Handle %",handle)) continue;
    const auto found=handles.find(handle);
    if(found!=handles.end())materialReads |= 1u<<static_cast<unsigned>(std::distance(wanted.begin(),std::find(wanted.begin(),wanted.end(),found->second)));
  }
}

bool Module::inspect(IDxcBlobUtf8* text, bool vertex, UINT targets, bool materialOutputs, bool transparentCoverage) {
  Text rest(text->GetStringPointer(), text->GetStringLength());
  while (!rest.empty()) {
    const size_t end = rest.find('\n');
    lines.emplace_back(rest.substr(0, end));
    if (end == Text::npos)
      break;
    rest.remove_prefix(end + 1);
  }
  Text function;
  bool inside = false, declaresWaveBitOr = false, entryBlock = true;
  bool entryCutout = false, laterOverlayCutout = false;
  unsigned entryDiscardsBeforeWave = 0;
  size_t waveLine = kMissing;
  std::optional<unsigned> waveResult;
  std::vector<size_t> transparentWaves;
  uint32_t transparentWaveCalls = 0, transparentWaveDeclarations = 0;
  for (size_t i = 0; i < lines.size(); ++i) {
    Text line = lines[i];
    line = trim(line.substr(0, line.find(';')));
    if (line.starts_with("define ")) {
      if (!function.empty() || !line.starts_with("define void @") || !line.ends_with("() {"))
        return false;
      function = line.substr(13, line.size() - 17);
      inside = true;
    } else if (line == "}") {
      inside = false;
    } else if (line == "ret void" && inside) {
      if (returnLine != kMissing)
        return false;
      returnLine = i;
    } else if (line.starts_with("declare ")) {
      if (declarationLine == kMissing)
        declarationLine = i;
      declaresLoad |= line.starts_with("declare i32 @dx.op.loadInput.i32(");
      declaresFloatLoad |= line.starts_with("declare float @dx.op.loadInput.f32(");
      declaresStore |= line.starts_with("declare void @dx.op.storeOutput.i32(");
    } else if (line.starts_with('!')) {
      const auto equals = line.find(" = ");
      unsigned index;
      if (equals != Text::npos && readField(line.substr(0, equals), "!", index)) {
        if (index > kMaxDisassembly || !nodes.emplace(index, i).second)
          return false;
        nextMetadata = (std::max)(nextMetadata, index + 1);
      }
    }
    if (line.find("%cvdc.owner.label") != Text::npos || line.find("%cvdc.fragment.z") != Text::npos ||
        line.find("%cvdc.fragment.bits") != Text::npos || line.find("@dx.op.quad") != Text::npos ||
        line.find("@dx.op.barrier") != Text::npos)
      return false;
    if (transparentCoverage && inside && line == "unreachable") return false;
    if (inside && (line.starts_with("br ") || line.starts_with("switch ") || line.starts_with("ret ") || line == "unreachable"))
      entryBlock = false;
    if (inside && line.find("@dx.op.discard(") != Text::npos) {
      ++discardCalls;
      if (entryBlock && !waveResult) ++entryDiscardsBeforeWave;
      unsigned condition;
      const bool conditional = line.ends_with(')') &&
          readField(line.substr(0, line.size() - 1), "call void @dx.op.discard(i32 82, i1 %", condition);
      if (discardCalls == 1) entryCutout = entryBlock && !waveResult && conditional;
      if (discardCalls == 2) laterOverlayCutout = !entryBlock && waveResult && conditional;
    }
    if (line.find("@dx.op.wave") == Text::npos)
      continue;
    if (vertex)
      return false;
    if (transparentCoverage) {
      if (inside) {
        const auto kind = transparentWaveCallKind(line);
        if (!kind) return false;
        transparentWaveCalls |= kind;
        transparentWaves.push_back(i);
      } else {
        const auto kind = transparentWaveDeclarationKind(line);
        if (!kind || (transparentWaveDeclarations & kind)) return false;
        transparentWaveDeclarations |= kind;
      }
      continue;
    }
    if (inside) {
      unsigned result;
      if (waveResult || !isWaveBitOrCall(line, result))
        return false;
      waveResult = result;
      waveLine = i;
    } else {
      constexpr Text declaration = "declare i32 @dx.op.waveActiveBit.i32(i32, i32, i8)";
      unsigned attributeGroup;
      if (declaresWaveBitOr || !line.starts_with(declaration) ||
          (line.size() != declaration.size() &&
           !readField(line.substr(declaration.size()), " #", attributeGroup)))
        return false;
      declaresWaveBitOr = true;
    }
  }
  // The original wave instruction and every discard are retained in the ID
  // variant. Splitting a draw for replay can change its wave neighbours, so
  // certify coverage separately. Cutouts before the wave in the entry block
  // cannot depend on it. Otherwise check reachability and data dependencies.
  waveOperation = transparentCoverage ? !transparentWaves.empty() : waveResult.has_value();
  waveDiscard = waveOperation && discardCalls;
  if (transparentCoverage) {
    if (transparentWaveCalls != transparentWaveDeclarations) return false;
    std::vector<Block> blocks;
    if (!controlFlow(blocks)) return false;
    for (const auto line : transparentWaves)
      if (discardCalls && discardCanFollowWave(line)) return false;
    independentWaveCoverage = waveOperation;
  } else if (waveOperation != declaresWaveBitOr || (waveDiscard && targets != 3 && targets != 4)) {
    return false;
  } else if (waveOperation) {
    independentWaveCoverage = entryDiscardsBeforeWave == discardCalls ||
        !discardCanFollowWave(waveLine) || waveCoverageIndependent(*waveResult);
    // Keep the already GPU-qualified four-target overlay path on its exact
    // original PSO. Its later cutout can depend on the wave; the general
    // independent-coverage proof must never claim that this is invariant.
    verifiedWaveOverlay = targets == 4 && discardCalls == 2 && entryCutout && laterOverlayCutout;
  }
  if (function.empty() || inside || returnLine == kMissing || declarationLine == kMissing || returnLine >= declarationLine)
    return false;

  const auto models = named("!dx.shaderModel = ");
  size_t model;
  if (models.size() != 1 || (model = node(models[0])) == kMissing)
    return false;
  const auto shaderModel = tuple(operand(lines[model]));
  if (shaderModel != Fields{vertex ? "!\"vs\"" : "!\"ps\"", "i32 6", "i32 0"})
    return false;

  const auto entries = named("!dx.entryPoints = ");
  size_t entryNode;
  if (entries.size() != 1 || (entryNode = node(entries[0])) == kMissing)
    return false;
  const auto entry = tuple(operand(lines[entryNode]));
  if (entry.size() != 5 || entry[0] != std::string("void ()* @").append(function) ||
      entry[1] != std::string("!\"").append(function).append("\""))
    return false;

  uint64_t flags = 0;
  if (entry[4] != "null") {
    const size_t propertyNode = node(entry[4]);
    if (propertyNode == kMissing)
      return false;
    const auto props = tuple(operand(lines[propertyNode]));
    if (props.size() != 2 || props[0] != "i32 0" || !readField(props[1], "i64 ", flags))
      return false;
  }
  // Forced early depth/stencil and unknown flags remain excluded. The wave
  // bit must agree with the inspected instructions in this module.
  if ((flags & ~uint64_t(kRawOrStructuredBuffers | kWaveOperations)) ||
      ((flags & kWaveOperations) != 0) != waveOperation)
    return false;

  const auto resources = named("!dx.resources = ");
  if (entry[3] != "null") {
    const size_t resourceNode = node(entry[3]);
    if (resourceNode == kMissing || resources.size() != 1 || resources[0] != entry[3])
      return false;
    const auto bindings = tuple(operand(lines[resourceNode]));
    if (bindings.size() != 4 || bindings[1] != "null")  // No UAVs in the SM 6.0 resource tuple.
      return false;
    if (materialOutputs && !vertex) materialRegisterReads(bindings[0]);
  } else if (!resources.empty()) {
    return false;
  }

  signatureLine = node(entry[2]);
  if (signatureLine == kMissing)
    return false;
  const auto sigs = tuple(operand(lines[signatureLine]));
  // Depth-only shaders have no output signature. A null output is admitted
  // only for a pixel shader with zero render targets, so the existing ID
  // rewrite and colour signature checks are unchanged.
  const bool valid = sigs.size() == 3 && sigs[2] == "null" &&
         signature(sigs[0], false, 0, input, !vertex && (targets == 3 || targets == 4 || (materialOutputs && targets == 1))) &&
         ((!vertex && !targets) ? sigs[1] == "null" : signature(sigs[1], !vertex, targets, output, false, materialOutputs)) &&
         input.samplePosition == output.depthLessEqual && (!output.depthLessEqual || !waveOperation) &&
         (vertex || (input.position != kMissing && (!output.depthLessEqual || verifyConservativeDepth(targets == 3 || targets == 4)))) &&
         viewDependencies();
  // Opaque hair declares every original material target and writes the exact
  // raster Z on every path to the single return. Its cutout code is preserved, so neither
  // the number nor the placement of discard instructions defines the class.
  solidHairCoverage = valid && !vertex && output.depthLessEqual &&
      (targets == 3 || targets == 4) && output.colorMask == (1u << targets) - 1u;
  return valid && (vertex || targets != 3 || !output.depthLessEqual || solidHairCoverage);
}

bool Module::waveCoverageIndependent(unsigned result) const {
  // DXIL disassembly uses numeric SSA names. Build the transitive use graph
  // in the actual function, including back edges; unknown uses fail closed.
  std::unordered_map<unsigned, std::vector<unsigned>> uses;
  std::unordered_set<unsigned> coverageUses;
  bool inside = false;
  for (Text line : lines) {
    line = trim(line.substr(0, line.find(';')));
    if (line.starts_with("define ")) { inside = true; continue; }
    if (line == "}") { inside = false; continue; }
    if (!inside) continue;
    const auto assignment = line.find(" = ");
    unsigned destination;
    const bool definition = assignment != Text::npos && readField(line.substr(0, assignment), "%", destination);
    Text operands = definition ? line.substr(assignment + 3) : line;
    const bool colourStore = operands.starts_with("call void @dx.op.storeOutput.") ||
                             operands.starts_with("tail call void @dx.op.storeOutput.");
    size_t cursor = 0;
    while ((cursor = operands.find('%', cursor)) != Text::npos) {
      const auto begin = ++cursor;
      while (cursor < operands.size() && operands[cursor] >= '0' && operands[cursor] <= '9') ++cursor;
      unsigned source;
      if (!readInt(operands.substr(begin, cursor - begin), source)) continue;
      if (definition) uses[source].push_back(destination);
      else if (!colourStore) coverageUses.insert(source);
    }
  }
  std::vector<unsigned> pending{result};
  std::unordered_set<unsigned> visited;
  while (!pending.empty()) {
    const auto value = pending.back();
    pending.pop_back();
    if (!visited.insert(value).second) continue;
    if (coverageUses.contains(value)) return false;
    const auto found = uses.find(value);
    if (found != uses.end()) pending.insert(pending.end(), found->second.begin(), found->second.end());
  }
  return true;
}

bool Module::controlFlow(std::vector<Block>& blocks) const {
  bool inside = false;
  constexpr Text labelPrefix = "; <label>:";
  for (size_t i = 0; i < lines.size(); ++i) {
    const Text raw = trim(lines[i]);
    const Text code = trim(raw.substr(0, raw.find(';')));
    if (code.starts_with("define ")) {
      inside = true;
      blocks.push_back({0, i + 1, kMissing, {}, false});
      continue;
    }
    if (!inside) continue;
    if (code == "}") {
      if (!blocks.back().terminated) return false;
      inside = false;
      break;
    }
    if (raw.starts_with(labelPrefix)) {
      Text idText = raw.substr(labelPrefix.size());
      unsigned id;
      if (!blocks.back().terminated || !readInt(idText.substr(0, idText.find_first_of(" \t;")), id)) return false;
      blocks.push_back({id, i + 1, kMissing, {}, false});
      continue;
    }
    if (code.empty()) continue;
    auto& block = blocks.back();
    if (block.terminated) return false;
    if (code.starts_with("br ")) {
      constexpr Text target = "label %";
      size_t cursor = 0;
      while ((cursor = code.find(target, cursor)) != Text::npos) {
        cursor += target.size();
        const auto start = cursor;
        while (cursor < code.size() && code[cursor] >= '0' && code[cursor] <= '9') ++cursor;
        unsigned id;
        if (!readInt(code.substr(start, cursor - start), id) ||
            (cursor < code.size() && code[cursor] != ',' && code[cursor] != ' ')) return false;
        block.successors.push_back(id);
      }
      if (!((code.starts_with("br label %") && block.successors.size() == 1) ||
            (code.starts_with("br i1 ") && block.successors.size() == 2))) return false;
      block.terminated = true;
    } else if (code == "ret void" || code == "unreachable") {
      block.terminated = true;
    } else if (code.starts_with("switch ") || code.starts_with("indirectbr ") ||
               code.starts_with("invoke ") || code.starts_with("callbr ") || code.ends_with(':')) {
      return false;
    }
    if (block.terminated) block.end = i + 1;
  }
  if (inside || blocks.empty()) return false;
  std::unordered_set<unsigned> labels;
  for (const auto& block : blocks)
    if (!block.terminated || !labels.insert(block.id).second) return false;
  for (const auto& block : blocks)
    for (const auto successor : block.successors)
      if (!labels.contains(successor) || successor == 0) return false;
  std::vector<unsigned> pending{blocks.front().id};
  std::unordered_set<unsigned> reachable;
  while (!pending.empty()) {
    const auto id = pending.back();
    pending.pop_back();
    if (!reachable.insert(id).second) continue;
    const auto block = std::find_if(blocks.begin(), blocks.end(), [&](const Block& b) { return b.id == id; });
    if (block == blocks.end()) return false;
    pending.insert(pending.end(), block->successors.begin(), block->successors.end());
  }
  return reachable.size() == blocks.size();
}

bool Module::depthStoreDominatesReturn(size_t storeLine) const {
  std::vector<Block> blocks;
  if (!controlFlow(blocks)) return false;
  const auto contains = [](const Block& block, size_t line) { return block.begin <= line && line < block.end; };
  const auto store = std::find_if(blocks.begin(), blocks.end(), [&](const Block& block) { return contains(block, storeLine); });
  const auto finish = std::find_if(blocks.begin(), blocks.end(), [&](const Block& block) { return contains(block, returnLine); });
  if (store == blocks.end() || finish == blocks.end()) return false;
  if (store == finish) return storeLine < returnLine;
  // A path reaching return without the store would have no proven exact Z.
  std::vector<unsigned> pending{blocks.front().id};
  std::unordered_set<unsigned> visited;
  while (!pending.empty()) {
    const auto id = pending.back();
    pending.pop_back();
    if (id == store->id || !visited.insert(id).second) continue;
    if (id == finish->id) return false;
    const auto block = std::find_if(blocks.begin(), blocks.end(), [&](const Block& b) { return b.id == id; });
    if (block == blocks.end()) return false;
    pending.insert(pending.end(), block->successors.begin(), block->successors.end());
  }
  return true;
}

bool Module::discardCanFollowWave(size_t waveLine) const {
  std::vector<Block> blocks;
  if (!controlFlow(blocks)) return true;
  const auto wave = std::find_if(blocks.begin(), blocks.end(), [&](const Block& block) {
    return block.begin <= waveLine && waveLine < block.end;
  });
  if (wave == blocks.end()) return true;
  const auto hasDiscard = [&](size_t begin, size_t end) {
    return std::any_of(lines.begin() + begin, lines.begin() + end, [](Text line) {
      return line.substr(0, line.find(';')).find("@dx.op.discard(") != Text::npos;
    });
  };
  if (hasDiscard(waveLine + 1, wave->end)) return true;
  std::vector<unsigned> pending = wave->successors;
  std::unordered_set<unsigned> visited;
  while (!pending.empty()) {
    const auto id = pending.back();
    pending.pop_back();
    if (!visited.insert(id).second) continue;
    const auto block = std::find_if(blocks.begin(), blocks.end(), [&](const Block& b) { return b.id == id; });
    if (block == blocks.end() || hasDiscard(block->begin, block->end)) return true;
    pending.insert(pending.end(), block->successors.begin(), block->successors.end());
  }
  return false;
}

// Every admitted conservative-depth shader must write exactly raster position Z.
// A depth computed in another way cannot share this fragment-depth certificate.
bool Module::verifyConservativeDepth(bool requireDominance) const {
  std::string depthValue;
  bool pastEntry = false;
  size_t depthStore = kMissing;
  bool entryStore = false;
  for (size_t i = 0; i < lines.size(); ++i) {
    Text line = lines[i];
    line = trim(line.substr(0,line.find(';')));
    pastEntry |= line.starts_with("br ") || line.starts_with("switch ") || line.starts_with("ret ") || line == "unreachable";
    if (line.starts_with("tail ")) line.remove_prefix(5);
    constexpr Text prefix = "call void @dx.op.storeOutput.f32(";
    if (!line.starts_with(prefix) || !line.ends_with(')')) continue;
    const auto args = split(line.substr(prefix.size(),line.size()-prefix.size()-1),',');
    unsigned element;
    if (args.size()!=5 || !readField(args[1],"i32 ",element)) return false;
    if (element!=output.depthElement) continue;
    unsigned value;
    if (!depthValue.empty() || args[0]!="i32 5" || args[2]!="i32 0" || args[3]!="i8 0" ||
        !readField(args[4],"float %",value)) return false;
    depthValue=std::string(args[4].substr(6));
    depthStore = i;
    entryStore = !pastEntry;
  }
  if (depthValue.empty() || (requireDominance && !entryStore && !depthStoreDominatesReturn(depthStore))) return false;
  const auto load = depthValue + " = call float @dx.op.loadInput.f32(i32 4, i32 " +
      std::to_string(input.positionElement) + ", i32 0, i8 2, i32 undef)";
  return std::any_of(lines.begin(),lines.end(),[&](Text line){return trim(line.substr(0,line.find(';')))==load;});
}

bool Module::usePositionDepth() {
  const auto fields=tuple(operand(lines[input.position]));
  if(fields.size()!=11)return false;
  unsigned mask=0;
  if(fields[10]!="null") {
    const auto usage=node(fields[10]);
    if(usage==kMissing)return false;
    const auto value=tuple(operand(lines[usage]));
    if(value.size()!=2 || value[0]!="i32 3" || !readField(value[1],"i32 ",mask) || mask>15)return false;
    if(mask&4)return true;
  }
  // Signature usage metadata can be shared by unrelated elements. Make a new
  // node for SV_Position only, retaining the original position packing.
  const auto ref="!"+std::to_string(nextMetadata++);
  std::string definition=lines[input.position].substr(0,lines[input.position].find(" = ")+3)+"!{";
  for(size_t i=0;i<10;++i)definition+=std::string(fields[i])+", ";
  lines[input.position]=std::move(definition)+ref+"}";
  lines.push_back(ref+" = !{i32 3, i32 "+std::to_string(mask|4)+"}");
  return true;
}

bool Module::createOutputSignature() {
  // The actual depth-only PS has no output list. Introduce precisely one
  // list for our new RTV without modifying its existing input signature.
  if (output.list != kMissing || output.elements || output.rows || signatureLine == kMissing)
    return false;
  const auto fields = tuple(operand(lines[signatureLine]));
  if (fields.size() != 3 || fields[1] != "null" || fields[2] != "null")
    return false;
  const auto ref = "!" + std::to_string(nextMetadata++);
  lines[signatureLine] = lines[signatureLine].substr(0, lines[signatureLine].find(" = ") + 3) +
      "!{" + std::string(fields[0]) + ", " + ref + ", null}";
  output.list = lines.size();
  lines.push_back(ref + " = !{}");
  return true;
}

bool Module::updateDependencies(UINT inputScalar, UINT outputScalar, bool vertex) {
  const UINT previousInput = dependencies[0], previousOutput = dependencies[1];
  if (inputScalar <= previousInput || outputScalar <= previousOutput)
    return false;
  const UINT oldStride = (previousOutput + 31) / 32, newStride = (outputScalar + 31) / 32;
  std::vector<uint32_t> result(2 + inputScalar * newStride);
  result[0] = inputScalar;
  result[1] = outputScalar;
  for (UINT i = 0; i < previousInput; ++i)
    std::copy_n(dependencies.data() + 2 + i * oldStride, oldStride, result.data() + 2 + i * newStride);
  // Preserve all original PSV dependencies and add the owner label and, in
  // pixel shaders, the exact raster position Z (second component of the MRT).
  const auto connect=[&](UINT in,UINT out){result[2+in*newStride+out/32]|=1u<<(out%32);};
  connect(inputScalar-1,outputScalar-(vertex?1:2));
  if(!vertex)connect(input.positionRow*4+2,outputScalar-1);
  std::string line = lines[viewLine].substr(0, lines[viewLine].find(" = ") + 3);
  line += "!{[" + std::to_string(result.size()) + " x i32] [";
  for (uint32_t n : result) {
    line += "i32 " + std::to_string(static_cast<int32_t>(n)) + ", ";
  }
  line.resize(line.size() - 2);
  lines[viewLine] = std::move(line) + "]}";
  return true;
}

void Module::append(Signature& sig, UINT row, UINT semanticIndex, bool varying, bool colour, UINT components) {
  auto ref = [](unsigned id) { return "!" + std::to_string(id); };
  const auto element = ref(nextMetadata++), index = ref(nextMetadata++), used = ref(nextMetadata++);
  auto& list = lines[sig.list];
  list.resize(list.find_last_not_of(" \t\r") + 1);
  list.replace(list.size() - 1, 1, (sig.elements ? ", " : "") + element + "}");
  lines.push_back(element + " = !{i32 " + std::to_string(sig.elements) +
                  ", !\"" + (colour ? "SV_Target" : kSemantic) + "\", i8 5, i8 " + (colour ? "16" : "0") +
                  ", " + index + ", i8 " + (varying ? "1" : "0") + ", i32 1, i8 " + std::to_string(components) + ", i32 " + std::to_string(row) +
                  ", i8 0, " + used + "}");
  lines.push_back(index + " = !{i32 " + std::to_string(semanticIndex) + "}");
  lines.push_back(used + " = !{i32 3, i32 " + std::to_string((1u<<components)-1) + "}");
}

std::string Module::rewrite(bool vertex, UINT linkRow, UINT target) {
  const UINT inputRow = vertex ? input.rows : linkRow;
  const UINT outputRow = vertex ? linkRow : target;
  if (inputRow >= kRows || outputRow >= kRows || linkRow >= kRows ||
      input.elements >= kRows || output.elements >= kRows ||
      !updateDependencies(inputRow * 4 + 1, outputRow * 4 + (vertex?1:2),vertex) ||
      (!vertex && !usePositionDepth()))
    return {};
  if (!vertex && !target && !createOutputSignature()) return {};
  append(input, inputRow, 0, !vertex, false);
  append(output, outputRow, vertex ? 0 : target, vertex, !vertex, vertex?1:2);

  std::string ir;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (i == returnLine) {
      ir += "  %cvdc.owner.label = call i32 @dx.op.loadInput.i32(i32 4, i32 " +
            std::to_string(input.elements) + ", i32 0, i8 0, i32 undef)\n";
      ir += "  call void @dx.op.storeOutput.i32(i32 5, i32 " + std::to_string(output.elements) +
            ", i32 0, i8 0, i32 %cvdc.owner.label)\n";
      if(!vertex) {
        ir += "  %cvdc.fragment.z = call float @dx.op.loadInput.f32(i32 4, i32 " +
            std::to_string(input.positionElement) + ", i32 0, i8 2, i32 undef)\n";
        ir += "  %cvdc.fragment.bits = bitcast float %cvdc.fragment.z to i32\n";
        ir += "  call void @dx.op.storeOutput.i32(i32 5, i32 " + std::to_string(output.elements) +
            ", i32 0, i8 1, i32 %cvdc.fragment.bits)\n";
      }
    }
    if (i == declarationLine) {
      if (!declaresLoad)
        ir += "declare i32 @dx.op.loadInput.i32(i32, i32, i32, i8, i32) nounwind readnone\n";
      if (!vertex && !declaresFloatLoad)
        ir += "declare float @dx.op.loadInput.f32(i32, i32, i32, i8, i32) nounwind readnone\n";
      if (!declaresStore)
        ir += "declare void @dx.op.storeOutput.i32(i32, i32, i32, i8, i32) nounwind\n";
    }
    ir += lines[i];
    ir += '\n';
  }
  return ir;
}

static_assert(RG_RENDERER_ID_PSO_CHECK_COUNT < 64);

enum class TargetKind { GBuffer, DepthOnly, BlendedMaterial, HairMaterial, TransparentMaterial };

uint64_t pipelineFailures(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, UINT labelSlot, bool forId = true,
                          TargetKind kind = TargetKind::GBuffer) {
  uint64_t failures = 0;
  const auto reject = [&](bool failed, unsigned check) { failures |= uint64_t(failed) << check; };
  reject(!source.pRootSignature, RG_RENDERER_ID_PSO_ROOT_SIGNATURE);
  reject(source.SampleDesc.Count != 1, RG_RENDERER_ID_PSO_SAMPLE_COUNT);
  reject(source.SampleDesc.Quality != 0, RG_RENDERER_ID_PSO_SAMPLE_QUALITY);
  reject(source.RasterizerState.ForcedSampleCount != 0, RG_RENDERER_ID_PSO_FORCED_SAMPLE_COUNT);
  reject(source.BlendState.AlphaToCoverageEnable != FALSE, RG_RENDERER_ID_PSO_ALPHA_TO_COVERAGE);
  reject(!source.DepthStencilState.DepthEnable, RG_RENDERER_ID_PSO_DEPTH_DISABLED);
  reject(source.DSVFormat == DXGI_FORMAT_UNKNOWN, RG_RENDERER_ID_PSO_DEPTH_FORMAT);
  reject(source.PrimitiveTopologyType != D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, RG_RENDERER_ID_PSO_TOPOLOGY);
  reject(source.GS.BytecodeLength || source.HS.BytecodeLength || source.DS.BytecodeLength,
         RG_RENDERER_ID_PSO_ADDITIONAL_SHADER_STAGES);
  reject(source.StreamOutput.NumEntries || source.StreamOutput.NumStrides, RG_RENDERER_ID_PSO_STREAM_OUTPUT);
  reject(forId && labelSlot >= D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, RG_RENDERER_ID_PSO_LABEL_SLOT);
  const auto& input = source.InputLayout;
  const bool validCount = input.NumElements && input.NumElements <= D3D12_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT &&
      (!forId || input.NumElements < D3D12_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT);
  reject(!input.pInputElementDescs, RG_RENDERER_ID_PSO_INPUT_LAYOUT);
  reject(!validCount, RG_RENDERER_ID_PSO_INPUT_ELEMENT_COUNT);
  const bool validGBuffer = (source.NumRenderTargets == 3 || source.NumRenderTargets == 4) &&
      source.RTVFormats[0] == DXGI_FORMAT_R10G10B10A2_UNORM && source.RTVFormats[1] == DXGI_FORMAT_R10G10B10A2_UNORM &&
      source.RTVFormats[2] == DXGI_FORMAT_R8G8B8A8_UNORM &&
      (source.NumRenderTargets != 4 || source.RTVFormats[3] == DXGI_FORMAT_R16G16B16A16_FLOAT);
  const bool validTargets = kind == TargetKind::DepthOnly ? source.NumRenderTargets == 0 :
      kind == TargetKind::HairMaterial ? source.NumRenderTargets == 1 && source.RTVFormats[0] == DXGI_FORMAT_R16G16B16A16_FLOAT :
      kind == TargetKind::TransparentMaterial ? source.NumRenderTargets == 3 &&
          source.RTVFormats[0] == DXGI_FORMAT_R16G16B16A16_FLOAT && source.RTVFormats[1] == DXGI_FORMAT_UNKNOWN &&
          source.RTVFormats[2] == DXGI_FORMAT_R8_UNORM :
      validGBuffer && (kind != TargetKind::BlendedMaterial || source.NumRenderTargets == 3);
  reject(!validTargets, RG_RENDERER_ID_PSO_GBUFFER_TARGETS);
  if (validTargets && kind != TargetKind::DepthOnly) {
    bool effectiveBlend = false;
    for (UINT i = 0; i < source.NumRenderTargets; ++i) {
      const auto& rt = source.BlendState.RenderTarget[source.BlendState.IndependentBlendEnable ? i : 0];
      if (kind == TargetKind::GBuffer) reject(rt.BlendEnable != FALSE, RG_RENDERER_ID_PSO_BLEND);
      effectiveBlend |= rt.BlendEnable && (rt.RenderTargetWriteMask & D3D12_COLOR_WRITE_ENABLE_ALL);
      reject(rt.LogicOpEnable != FALSE, RG_RENDERER_ID_PSO_LOGIC_OP);
    }
    reject((kind == TargetKind::BlendedMaterial || kind == TargetKind::HairMaterial ||
        kind == TargetKind::TransparentMaterial) && !effectiveBlend, RG_RENDERER_ID_PSO_BLEND);
    // RT3 is velocity. A draw that writes only velocity or no colour cannot
    // certify an opaque material by a coincident depth value.
    reject(!has_material_writes(source), RG_RENDERER_ID_PSO_MATERIAL_WRITES);
  }
  if (input.pInputElementDescs && validCount)
    for (UINT i = 0; i < input.NumElements; ++i) {
      const auto& e = input.pInputElementDescs[i];
      reject(forId && e.InputSlot == labelSlot, RG_RENDERER_ID_PSO_LABEL_SLOT_IN_USE);
      reject(!e.SemanticName, RG_RENDERER_ID_PSO_INPUT_SEMANTIC_MISSING);
      reject(forId && e.SemanticName && !_stricmp(e.SemanticName, kSemantic), RG_RENDERER_ID_PSO_LABEL_SEMANTIC_IN_USE);
    }
  return failures;
}

uint64_t opaqueHairFailures(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, bool clipDistance) {
  const auto& d = source.DepthStencilState;
  uint64_t failures = 0;
  const auto reject = [&](bool failed, unsigned check) { failures |= uint64_t(failed) << check; };
  // The hair proxy's writable stencil state is symmetric. Keep the original
  // DSV and dynamic stencil reference when adding the ID render target.
  const auto replacesOnPass = [](const D3D12_DEPTH_STENCILOP_DESC& face) {
    return face.StencilFunc == D3D12_COMPARISON_FUNC_ALWAYS &&
           face.StencilFailOp == D3D12_STENCIL_OP_KEEP &&
           face.StencilDepthFailOp == D3D12_STENCIL_OP_KEEP &&
           face.StencilPassOp == D3D12_STENCIL_OP_REPLACE;
  };
  const bool hairProxyReplace = clipDistance && d.StencilReadMask == 0xE0 &&
                                d.StencilWriteMask == 0xFF &&
                                replacesOnPass(d.FrontFace) && replacesOnPass(d.BackFace);
  const auto comparison = d.FrontFace.StencilFunc == D3D12_COMPARISON_FUNC_EQUAL ?
      D3D12_COMPARISON_FUNC_EQUAL : D3D12_COMPARISON_FUNC_ALWAYS;
  const auto writesStencil = [&](const D3D12_DEPTH_STENCILOP_DESC& face) {
    return d.StencilWriteMask && (face.StencilFailOp != D3D12_STENCIL_OP_KEEP ||
           face.StencilDepthFailOp != D3D12_STENCIL_OP_KEEP || face.StencilPassOp != D3D12_STENCIL_OP_KEEP);
  };
  reject(source.DSVFormat != DXGI_FORMAT_D32_FLOAT_S8X24_UINT, RG_RENDERER_ID_PSO_HAIR_DEPTH_FORMAT);
  reject(source.SampleMask != UINT_MAX, RG_RENDERER_ID_PSO_HAIR_SAMPLE_MASK);
  reject(source.RasterizerState.FillMode != D3D12_FILL_MODE_SOLID, RG_RENDERER_ID_PSO_HAIR_FILL_MODE);
  reject(source.RasterizerState.ConservativeRaster != D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF,
         RG_RENDERER_ID_PSO_HAIR_CONSERVATIVE_RASTER);
  reject(source.RasterizerState.DepthBias != 0 || source.RasterizerState.SlopeScaledDepthBias != 0,
         RG_RENDERER_ID_PSO_HAIR_DEPTH_BIAS);
  reject(d.DepthFunc != D3D12_COMPARISON_FUNC_GREATER_EQUAL, RG_RENDERER_ID_PSO_HAIR_DEPTH_FUNC);
  reject(!d.StencilEnable, RG_RENDERER_ID_PSO_HAIR_STENCIL_DISABLED);
  reject(comparison == D3D12_COMPARISON_FUNC_EQUAL && !d.StencilReadMask, RG_RENDERER_ID_PSO_HAIR_STENCIL_READ_MASK);
  reject(comparison == D3D12_COMPARISON_FUNC_ALWAYS && !clipDistance, RG_RENDERER_ID_PSO_HAIR_CLIP_DISTANCE_MISSING);
  reject(d.FrontFace.StencilFunc != comparison, RG_RENDERER_ID_PSO_HAIR_FRONT_STENCIL_FUNC);
  reject(d.BackFace.StencilFunc != comparison, RG_RENDERER_ID_PSO_HAIR_BACK_STENCIL_FUNC);
  reject(!hairProxyReplace && writesStencil(d.FrontFace), RG_RENDERER_ID_PSO_HAIR_FRONT_STENCIL_WRITE);
  reject(!hairProxyReplace && writesStencil(d.BackFace), RG_RENDERER_ID_PSO_HAIR_BACK_STENCIL_WRITE);
  return failures;
}

bool waveDiscardPipeline(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) {
  const auto& d = source.DepthStencilState;
  const auto& front = d.FrontFace;
  const auto& back = d.BackFace;
  const auto supportedStencil = [](const D3D12_DEPTH_STENCILOP_DESC& face) {
    return face.StencilFunc == D3D12_COMPARISON_FUNC_ALWAYS &&
           face.StencilFailOp == D3D12_STENCIL_OP_KEEP &&
           face.StencilDepthFailOp == D3D12_STENCIL_OP_KEEP &&
           (face.StencilPassOp == D3D12_STENCIL_OP_KEEP || face.StencilPassOp == D3D12_STENCIL_OP_REPLACE);
  };
  return source.DSVFormat == DXGI_FORMAT_D32_FLOAT_S8X24_UINT && source.SampleMask == UINT_MAX &&
         source.RasterizerState.FillMode == D3D12_FILL_MODE_SOLID &&
         source.RasterizerState.ConservativeRaster == D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF &&
         !source.RasterizerState.DepthBias && !source.RasterizerState.SlopeScaledDepthBias &&
         d.DepthFunc == D3D12_COMPARISON_FUNC_GREATER_EQUAL && d.StencilEnable &&
         supportedStencil(front) && supportedStencil(back) && front.StencilPassOp == back.StencilPassOp;
}

bool waveDependentPipeline(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) {
  const auto& d = source.DepthStencilState;
  return waveDiscardPipeline(source) && d.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL &&
      d.StencilReadMask == 0xFF && d.StencilWriteMask == 0xFF &&
      d.FrontFace.StencilPassOp == D3D12_STENCIL_OP_REPLACE &&
      d.BackFace.StencilPassOp == D3D12_STENCIL_OP_REPLACE;
}

bool affineReplayLayout(const D3D12_INPUT_LAYOUT_DESC& input) {
  if (!splitIaSafe(input)) return false;
  // The actual instanced affine transform is required. Material names and
  // shader hashes do not qualify a PSO.
  UINT slot = UINT_MAX, bits = 0;
  for (UINT i = 0; i < input.NumElements; ++i) {
    const auto& e = input.pInputElementDescs[i];
    if (!e.SemanticName) return false;
    if (_stricmp(e.SemanticName,"INSTANCE_TRANSFORM")) continue;
    if (e.SemanticIndex >= 3 || (bits & (1u<<e.SemanticIndex)) ||
        e.Format != DXGI_FORMAT_R32G32B32A32_FLOAT || e.AlignedByteOffset != 16*e.SemanticIndex ||
        e.InputSlotClass != D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA || e.InstanceDataStepRate != 1)
      return false;
    if (slot == UINT_MAX) slot = e.InputSlot;
    if (slot != e.InputSlot) return false;
    bits |= 1u<<e.SemanticIndex;
  }
  return bits == 7;
}

bool independentDepthRaster(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, bool allowBias = false) {
  return source.DSVFormat == DXGI_FORMAT_D32_FLOAT_S8X24_UINT && source.SampleMask == UINT_MAX &&
         source.RasterizerState.FillMode == D3D12_FILL_MODE_SOLID &&
         source.RasterizerState.ConservativeRaster == D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF &&
         (allowBias || !source.RasterizerState.DepthBias) && !source.RasterizerState.SlopeScaledDepthBias &&
         source.DepthStencilState.DepthFunc == D3D12_COMPARISON_FUNC_GREATER_EQUAL &&
         source.StreamOutput.RasterizedStream == 0 && affineReplayLayout(source.InputLayout);
}

bool hairSolidPipeline(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) {
  const auto& d=source.DepthStencilState;
  const auto keepsStencil=[&](const D3D12_DEPTH_STENCILOP_DESC& face) {
    return face.StencilFunc==D3D12_COMPARISON_FUNC_EQUAL &&
        (!d.StencilWriteMask || (face.StencilFailOp==D3D12_STENCIL_OP_KEEP &&
          face.StencilDepthFailOp==D3D12_STENCIL_OP_KEEP && face.StencilPassOp==D3D12_STENCIL_OP_KEEP));
  };
  return !pipelineFailures(source,0,false) && independentDepthRaster(source) && d.StencilEnable && d.StencilReadMask &&
      keepsStencil(d.FrontFace) && keepsStencil(d.BackFace);
}

MaterialClass transparentPipelineClass(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) {
  if (source.NumRenderTargets != 3 || source.DSVFormat != DXGI_FORMAT_D32_FLOAT)
    return MaterialClass::None;
  const auto& d = source.DepthStencilState;
  const auto& r = source.RasterizerState;
  const auto& blend = source.BlendState;
  const auto& rt = blend.RenderTarget[0];
  if (pipelineFailures(source, 0, false, TargetKind::TransparentMaterial) ||
      source.SampleMask != UINT_MAX ||
      d.DepthWriteMask != D3D12_DEPTH_WRITE_MASK_ZERO || d.DepthFunc != D3D12_COMPARISON_FUNC_GREATER_EQUAL ||
      d.StencilEnable || r.FillMode != D3D12_FILL_MODE_SOLID ||
      r.ConservativeRaster != D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF ||
      r.DepthBias || r.DepthBiasClamp || r.SlopeScaledDepthBias || source.StreamOutput.RasterizedStream != 0 ||
      !affineReplayLayout(source.InputLayout) || blend.IndependentBlendEnable || !rt.BlendEnable || rt.LogicOpEnable ||
      rt.RenderTargetWriteMask != D3D12_COLOR_WRITE_ENABLE_ALL || rt.SrcBlend != D3D12_BLEND_ONE ||
      rt.SrcBlendAlpha != D3D12_BLEND_ONE || rt.BlendOp != D3D12_BLEND_OP_ADD || rt.BlendOpAlpha != D3D12_BLEND_OP_ADD)
    return MaterialClass::None;
  if (rt.DestBlend == D3D12_BLEND_SRC1_COLOR && rt.DestBlendAlpha == D3D12_BLEND_INV_SRC_ALPHA)
    return MaterialClass::TransparentGlass;
  if (rt.DestBlend == D3D12_BLEND_INV_SRC_ALPHA && rt.DestBlendAlpha == D3D12_BLEND_INV_SRC_ALPHA)
    return MaterialClass::TransparentPremultiplied;
  if (rt.DestBlend == D3D12_BLEND_SRC_ALPHA && rt.DestBlendAlpha == D3D12_BLEND_SRC_ALPHA)
    return MaterialClass::TransparentSourceAlpha;
  return MaterialClass::None;
}

bool solidHairReplayCandidate(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) {
  const auto& d = source.DepthStencilState;
  if ((source.NumRenderTargets != 3 && source.NumRenderTargets != 4) || pipelineFailures(source, 0, false) ||
      !independentDepthRaster(source) || d.DepthWriteMask != D3D12_DEPTH_WRITE_MASK_ALL ||
      d.StencilReadMask != 0xE0 || d.StencilWriteMask != 0xFF)
    return false;
  // The actual shader and clip distance are checked by the worker. The
  // symmetric EQUAL/KEEP and ALWAYS states are decided by the PSO, not by
  // a guessed relationship between stencil and the number of shader cutouts.
  return !opaqueHairFailures(source, true);
}

bool solidHairReplayClass(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, const Module& vs, const Module& ps) {
  return ps.hasSolidHairCoverage() && solidHairReplayCandidate(source) &&
      !opaqueHairFailures(source, vs.hasClipDistance());
}

Status inspectPair(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, Dxc& dxc, Module& vs, Module& ps,
                   bool rewrite, bool materialOutputs = false, bool transparentCoverage = false) {
  if (!supportedContainer(source.VS, true) || !supportedContainer(source.PS, false))
    return Status::UnsupportedShader;
  if (!dxc.initialize(rewrite))
    return Status::CompilerUnavailable;
  ComPtr<IDxcBlobUtf8> vsText, psText;
  if (!dxc.disassemble(source.VS, vsText) || !dxc.disassemble(source.PS, psText))
    return Status::RewriteFailed;
  if (!vs.inspect(vsText.Get(), true, source.NumRenderTargets) ||
      !ps.inspect(psText.Get(), false, source.NumRenderTargets, materialOutputs, transparentCoverage))
    return Status::UnsupportedShader;
  return Status::Ok;
}

bool replaySafe(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, const Module& vs, const Module& ps) {
  if (!noInstanceId(source.VS) || !vs.hasVertexPosition() || !vs.hasClipDistance() || vs.hasInstanceId() ||
      !ps.hasReplayPixelInputs())
    return false;
  if (ps.hasConservativeDepth()) return solidHairReplayClass(source, vs, ps);
  // EQUAL was admitted as a candidate solely for the conservative-depth hair
  // class above. Ordinary wave replay remains independent of scene stencil.
  const auto& d = source.DepthStencilState;
  // Read-only non-wave materials retain the entire cutout program and
  // raster depth. The actual symmetric stencil state cannot condition
  // coverage, and the original draw must write depth.
  const bool opaqueSolid = !ps.hasWaveOnly() && !ps.hasWaveDiscard() &&
      d.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL && waveDiscardPipeline(source);
  return opaque_replay_candidate(source) &&
      (!d.StencilEnable || (d.FrontFace.StencilFunc == D3D12_COMPARISON_FUNC_ALWAYS &&
                            d.BackFace.StencilFunc == D3D12_COMPARISON_FUNC_ALWAYS)) &&
      (opaqueSolid || ps.hasWaveOnly() || (ps.hasWaveDiscard() &&
        ((ps.hasIndependentWaveCoverage() && waveDiscardPipeline(source)) ||
         (ps.hasVerifiedWaveOverlay() && waveDependentPipeline(source)))));
}

uint32_t inspectedFeatures(const Module& vs, const Module& ps, bool canReplay) {
  return RG_ID_SHADER_INSPECTED | (ps.discardCount() ? RG_ID_SHADER_DISCARD : 0u) |
         (ps.hasWaveOnly() || ps.hasWaveDiscard() ? RG_ID_SHADER_WAVE : 0u) |
         (vs.hasClipDistance() ? RG_ID_SHADER_CLIP_DISTANCE : 0u) |
         (vs.hasInstanceId() ? RG_ID_SHADER_INSTANCE_ID : 0u) |
         (canReplay ? RG_ID_SHADER_OPAQUE_REPLAY : 0u) |
         (canReplay && ps.hasSolidHairCoverage() ? RG_ID_SHADER_HAIR_SOLID : 0u) |
         (ps.hasIndependentWaveCoverage() ? RG_ID_SHADER_WAVE_COVERAGE_INDEPENDENT : 0u) |
         (ps.hasVerifiedWaveOverlay() ? RG_ID_SHADER_WAVE_OVERLAY_COMPATIBILITY : 0u) |
         (ps.hasSolidHairCoverage() ? RG_ID_SHADER_HAIR_EXACT_DEPTH : 0u);
}

bool depthReplayShaders(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, const Module& vs, const Module& ps) {
  return noInstanceId(source.VS) && vs.hasVertexPosition() && vs.hasClipDistance() && !vs.hasInstanceId() &&
      ps.hasReplayPixelInputs() && !ps.hasConservativeDepth() && !ps.hasWaveOnly() && !ps.hasWaveDiscard() &&
      ps.discardCount() >= 1 && ps.discardCount() <= 2;
}

Status assembleOwnerVariant(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, UINT labelSlot, ID3D12Device* device,
                            Dxc& dxc, Module& vs, Module& ps, ComPtr<ID3D12PipelineState>& variant) {
  const UINT linkRow = (std::max)(vs.linkRows(true), ps.linkRows(false));
  const auto vsIr = vs.rewrite(true, linkRow, source.NumRenderTargets);
  const auto psIr = ps.rewrite(false, linkRow, source.NumRenderTargets);
  ComPtr<IDxcBlob> vsCode, psCode;
  if (vsIr.empty() || psIr.empty() || !dxc.assemble(vsIr, vsCode) || !dxc.assemble(psIr, psCode))
    return Status::RewriteFailed;

  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = source;
  std::vector<D3D12_INPUT_ELEMENT_DESC> layout(source.InputLayout.pInputElementDescs,
                                             source.InputLayout.pInputElementDescs + source.InputLayout.NumElements);
  layout.push_back({kSemantic, 0, DXGI_FORMAT_R32_UINT, labelSlot, 0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1});
  desc.InputLayout = {layout.data(), static_cast<UINT>(layout.size())};
  desc.VS = {vsCode->GetBufferPointer(), vsCode->GetBufferSize()};
  desc.PS = {psCode->GetBufferPointer(), psCode->GetBufferSize()};
  desc.CachedPSO = {};
  if (!desc.BlendState.IndependentBlendEnable)
    for (UINT i = 1; i < source.NumRenderTargets; ++i)
      desc.BlendState.RenderTarget[i] = desc.BlendState.RenderTarget[0];
  desc.BlendState.IndependentBlendEnable = TRUE;
  desc.BlendState.RenderTarget[source.NumRenderTargets] = {
      FALSE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD,
      D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD, D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_RED|D3D12_COLOR_WRITE_ENABLE_GREEN};
  desc.RTVFormats[desc.NumRenderTargets++] = DXGI_FORMAT_R32G32_UINT;
  if (FAILED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&variant))) || !variant) {
    variant.Reset();
    return Status::PipelineFailed;
  }
  return Status::Ok;
}

}  // namespace

bool has_material_writes(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept {
  for (UINT i = 0; i < (std::min)(source.NumRenderTargets, 3u); ++i) {
    const auto& rt = source.BlendState.RenderTarget[source.BlendState.IndependentBlendEnable ? i : 0];
    if (rt.RenderTargetWriteMask & D3D12_COLOR_WRITE_ENABLE_ALL) return true;
  }
  return false;
}

bool split_replay_safe(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept {
  return splitIaSafe(source.InputLayout) && noInstanceId(source.VS);
}

bool opaque_replay_candidate(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept {
  if (solidHairReplayCandidate(source)) return true;
  const auto& d = source.DepthStencilState;
  if (pipelineFailures(source,0,false) || source.DSVFormat != DXGI_FORMAT_D32_FLOAT_S8X24_UINT ||
      source.SampleMask != UINT_MAX || source.RasterizerState.FillMode != D3D12_FILL_MODE_SOLID ||
      source.RasterizerState.ConservativeRaster != D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF ||
      source.RasterizerState.DepthBias || source.RasterizerState.SlopeScaledDepthBias ||
      (d.DepthWriteMask != D3D12_DEPTH_WRITE_MASK_ALL && d.DepthWriteMask != D3D12_DEPTH_WRITE_MASK_ZERO) ||
      d.DepthFunc != D3D12_COMPARISON_FUNC_GREATER_EQUAL ||
      (d.StencilEnable && (d.FrontFace.StencilFunc != D3D12_COMPARISON_FUNC_ALWAYS || d.BackFace.StencilFunc != D3D12_COMPARISON_FUNC_ALWAYS)) ||
      !affineReplayLayout(source.InputLayout))
    return false;
  return true;
}

bool depth_replay_candidate(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept {
  const auto& d = source.DepthStencilState;
  const auto stencilIndependent = [](const D3D12_DEPTH_STENCILOP_DESC& face) {
    return face.StencilFunc == D3D12_COMPARISON_FUNC_ALWAYS &&
           face.StencilFailOp == D3D12_STENCIL_OP_KEEP && face.StencilDepthFailOp == D3D12_STENCIL_OP_KEEP &&
           (face.StencilPassOp == D3D12_STENCIL_OP_KEEP || face.StencilPassOp == D3D12_STENCIL_OP_REPLACE);
  };
  // These stencil operations cannot condition a fragment's coverage. Their
  // writes may be disabled on the private DSV while preserving raster depth.
  return !pipelineFailures(source, 0, false, TargetKind::DepthOnly) && independentDepthRaster(source) &&
         d.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL &&
         (!d.StencilEnable || (stencilIndependent(d.FrontFace) && stencilIndependent(d.BackFace) &&
                              d.FrontFace.StencilPassOp == d.BackFace.StencilPassOp));
}

bool depth_owner_candidate(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept {
  return source.PS.pShaderBytecode && source.PS.BytecodeLength && depth_replay_candidate(source);
}

bool blended_material_candidate(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept {
  const auto& d = source.DepthStencilState;
  // Qualification here only describes a material-writing read-only shader
  // pair. Coverage depends on the original dynamic bindings and blend/stencil.
  if (d.DepthWriteMask != D3D12_DEPTH_WRITE_MASK_ALL && d.DepthWriteMask != D3D12_DEPTH_WRITE_MASK_ZERO) return false;
  if (transparentPipelineClass(source) != MaterialClass::None) return true;
  if (hairSolidPipeline(source)) return true;
  if (source.NumRenderTargets == 1) {
    return !pipelineFailures(source, 0, false, TargetKind::HairMaterial) && independentDepthRaster(source) &&
        d.StencilEnable && d.FrontFace.StencilFunc == D3D12_COMPARISON_FUNC_EQUAL &&
        d.BackFace.StencilFunc == D3D12_COMPARISON_FUNC_EQUAL && d.StencilReadMask;
  }
  // The biased decal family is distinct from the original zero-bias path.
  // Preserve the actual bias in later tests: no relaxation of the depth gate.
  const bool biased = source.RasterizerState.DepthBias == 838 && source.RasterizerState.DepthBiasClamp == 0 && !d.StencilEnable;
  return !pipelineFailures(source, 0, false, TargetKind::BlendedMaterial) && independentDepthRaster(source, biased);
}

Status inspect_opaque_replay(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source,
                            uint32_t& shaderFeatures) noexcept {
  shaderFeatures = 0;
  try {
    if (!opaque_replay_candidate(source)) return Status::UnsupportedPipeline;
    Dxc dxc;
    Module vs, ps;
    const auto status = inspectPair(source, dxc, vs, ps, false);
    if (status != Status::Ok) return status;
    const bool canReplay = replaySafe(source, vs, ps);
    shaderFeatures = inspectedFeatures(vs, ps, canReplay);
    return canReplay ? Status::Ok : Status::UnsupportedShader;
  } catch (...) {
    return Status::RewriteFailed;
  }
}

Status inspect_depth_replay(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source,
                            uint32_t& shaderFeatures) noexcept {
  shaderFeatures = 0;
  try {
    if (!depth_replay_candidate(source)) return Status::UnsupportedPipeline;
    Dxc dxc;
    Module vs, ps;
    if (!source.PS.BytecodeLength) {
      // D3D12 depth-only draws may intentionally have no PS. Preserve that
      // absence and inspect the actual VS under the existing raster contract.
      if (!supportedContainer(source.VS, true)) return Status::UnsupportedShader;
      if (!dxc.initialize(false)) return Status::CompilerUnavailable;
      ComPtr<IDxcBlobUtf8> text;
      if (!dxc.disassemble(source.VS, text)) return Status::RewriteFailed;
      if (!vs.inspect(text.Get(), true, 0)) return Status::UnsupportedShader;
      shaderFeatures = inspectedFeatures(vs, ps, false);
      return noInstanceId(source.VS) && vs.hasVertexPosition() && vs.hasClipDistance() && !vs.hasInstanceId() ?
          Status::Ok : Status::UnsupportedShader;
    }
    const auto status = inspectPair(source, dxc, vs, ps, false);
    if (status != Status::Ok) return status;
    const bool safe = depthReplayShaders(source, vs, ps);
    shaderFeatures = inspectedFeatures(vs, ps, false);
    return safe ? Status::Ok : Status::UnsupportedShader;
  } catch (...) {
    return Status::RewriteFailed;
  }
}

Status prepare_depth_owner(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, UINT labelSlot,
                           ID3D12Device* device, ComPtr<ID3D12PipelineState>& variant,
                           uint64_t& failedChecks, uint32_t* shaderFeatures) noexcept {
  variant.Reset();
  if (shaderFeatures) *shaderFeatures = 0;
  try {
    failedChecks = device ? pipelineFailures(source, labelSlot, true, TargetKind::DepthOnly) :
        uint64_t{1} << RG_RENDERER_ID_PSO_DEVICE;
    if (failedChecks || !depth_owner_candidate(source)) return Status::UnsupportedPipeline;
    Dxc dxc;
    Module vs, ps;
    const auto status = inspectPair(source, dxc, vs, ps, true);
    if (status != Status::Ok) return status;
    if (shaderFeatures) *shaderFeatures = inspectedFeatures(vs, ps, false);
    if (!depthReplayShaders(source, vs, ps)) return Status::UnsupportedShader;
    return assembleOwnerVariant(source, labelSlot, device, dxc, vs, ps, variant);
  } catch (...) {
    return Status::RewriteFailed;
  }
}

Status inspect_blended_material(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source,
                                uint32_t& shaderFeatures, MaterialClass* materialClass,
                                uint32_t* materialRegisterMask) noexcept {
  shaderFeatures = 0;
  if (materialClass) *materialClass = MaterialClass::None;
  if (materialRegisterMask) *materialRegisterMask = 0;
  try {
    if (!blended_material_candidate(source)) return Status::UnsupportedPipeline;
    const auto transparentClass = transparentPipelineClass(source);
    Dxc dxc;
    Module vs, ps;
    const auto status = inspectPair(source, dxc, vs, ps, false, true, transparentClass != MaterialClass::None);
    if (status != Status::Ok) return status;
    if (transparentClass != MaterialClass::None) {
      // Non-dual-source material shaders may also write the original R8
      // auxiliary target. Keep both outputs in the unmodified shader; the
      // private zero-RT replay still observes only fragment depth.
      const auto outputs=ps.colorMask();
      const bool validOutputs=transparentClass==MaterialClass::TransparentGlass?outputs==3u:outputs==1u || outputs==5u;
      shaderFeatures = inspectedFeatures(vs, ps, false);
      if (!noInstanceId(source.VS) || !vs.hasVertexPosition() || !vs.hasClipDistance() || vs.hasInstanceId() ||
          !ps.hasReplayPixelInputs() || ps.hasConservativeDepth() || !validOutputs ||
          ((ps.hasWaveOnly() || ps.hasWaveDiscard()) && !ps.hasIndependentWaveCoverage())) return Status::UnsupportedShader;
      if (materialClass) *materialClass = transparentClass;
      if (materialRegisterMask) *materialRegisterMask = ps.materialRegisterMask();
      return Status::Ok;
    }
    const bool hairSolid=hairSolidPipeline(source);
    const bool safe = noInstanceId(source.VS) && vs.hasVertexPosition() && vs.hasClipDistance() && !vs.hasInstanceId() &&
        ps.hasReplayPixelInputs() && !ps.hasWaveOnly() && !ps.hasWaveDiscard() &&
        (hairSolid || ps.discardCount() <= 2u);
    const bool hairReplay = hairSolid && replaySafe(source, vs, ps) && ps.hasSolidHairCoverage();
    shaderFeatures = inspectedFeatures(vs, ps, hairReplay);
    if (!safe) return Status::UnsupportedShader;
    MaterialClass qualified = MaterialClass::None;
    if (hairSolid) {
      if (ps.discardCount() && ps.colorMask() == (1u<<source.NumRenderTargets)-1u &&
          (ps.materialRegisterMask() & 3u)==3u)
        qualified=MaterialClass::HairSolid;
    } else if (source.NumRenderTargets == 1) {
      if (ps.hasConservativeDepth() && ps.colorMask() == 1 && ps.discardCount() <= 1 &&
          (ps.materialRegisterMask() & 1u))
        qualified = MaterialClass::HairBaseColor;
    } else if (!ps.hasConservativeDepth()) {
      if (ps.colorMask() == 7)
        qualified = source.RasterizerState.DepthBias ? MaterialClass::GBufferDecalBias : MaterialClass::GBufferBlend;
      else if (ps.colorMask() == 5 && source.RasterizerState.DepthBias == 838) {
        // A missing colour output cannot establish a contribution to that
        // render target. Require its effective PSO write mask to be disabled.
        const auto& blend = source.BlendState;
        if (!(blend.RenderTarget[blend.IndependentBlendEnable ? 1 : 0].RenderTargetWriteMask & D3D12_COLOR_WRITE_ENABLE_ALL))
          qualified = MaterialClass::GBufferEmissive;
      }
    }
    if (materialClass) *materialClass = qualified;
    if (materialRegisterMask && qualified!=MaterialClass::None) *materialRegisterMask=ps.materialRegisterMask();
    return qualified != MaterialClass::None || hairReplay ? Status::Ok : Status::UnsupportedShader;
  } catch (...) {
    return Status::RewriteFailed;
  }
}

D3D12_GRAPHICS_PIPELINE_STATE_DESC opaque_replay_desc(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, uint32_t shaderFeatures) noexcept {
  auto desc = source;
  desc.CachedPSO = {};
  desc.NumRenderTargets = 0;
  for (auto& format : desc.RTVFormats) format = DXGI_FORMAT_UNKNOWN;
  // The EQUAL test depends on the original stencil content. The recorded
  // draw must copy that plane and retain the dynamic reference. ALWAYS
  // variants have no stencil-dependent coverage.
  desc.DepthStencilState.StencilEnable = (shaderFeatures & RG_ID_SHADER_HAIR_SOLID) &&
      source.DepthStencilState.FrontFace.StencilFunc == D3D12_COMPARISON_FUNC_EQUAL;
  desc.DepthStencilState.StencilWriteMask = 0;
  desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
  return desc;
}

D3D12_GRAPHICS_PIPELINE_STATE_DESC transparent_replay_desc(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept {
  auto desc = opaque_replay_desc(source);
  desc.DSVFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  desc.BlendState = {};
  for (auto& rt : desc.BlendState.RenderTarget) {
    rt = {FALSE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD,
        D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD, D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
  }
  return desc;
}

Status prepare(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, UINT labelSlot,
               ID3D12Device* device, ComPtr<ID3D12PipelineState>& variant, Pass& pass,
               uint64_t& failedChecks, bool* opaqueReplaySafe, uint32_t* shaderFeatures, bool* materialReplaySafe) noexcept {
  variant.Reset();
  pass = Pass::None;
  if (opaqueReplaySafe) *opaqueReplaySafe = false;
  if (materialReplaySafe) *materialReplaySafe = false;
  if (shaderFeatures) *shaderFeatures = 0;
  try {
    failedChecks = device ? pipelineFailures(source, labelSlot) : uint64_t{1} << RG_RENDERER_ID_PSO_DEVICE;
    if (failedChecks) return Status::UnsupportedPipeline;
    Dxc dxc;
    Module vs, ps;
    const auto status = inspectPair(source, dxc, vs, ps, true);
    if (status != Status::Ok) return status;
    const bool canReplay = replaySafe(source, vs, ps);
    if (opaqueReplaySafe) *opaqueReplaySafe = canReplay;
    if (shaderFeatures) *shaderFeatures = inspectedFeatures(vs, ps, canReplay);
    if (ps.hasWaveDiscard() && !(ps.hasIndependentWaveCoverage() ?
        waveDiscardPipeline(source) : waveDependentPipeline(source)))
      return Status::UnsupportedShader;
    if (ps.hasConservativeDepth()) {
      failedChecks = opaqueHairFailures(source, vs.hasClipDistance());
      if (failedChecks) return Status::UnsupportedPipeline;
      if (source.NumRenderTargets == 3 && !canReplay) return Status::UnsupportedShader;
    }

    const auto variantStatus = assembleOwnerVariant(source, labelSlot, device, dxc, vs, ps, variant);
    if (variantStatus != Status::Ok) return variantStatus;
    pass = ps.hasConservativeDepth() ? Pass::OpaqueHair : Pass::GBuffer;
    if (materialReplaySafe && pass==Pass::GBuffer) {
      // The zero-colour clone already has separate qualification in the
      // classic mask. For the original-rate material proof, require a
      // read-only material shader with audited interpolation, raster depth
      // and the original depth write. Draws without discard are admissible.
      const auto& d=source.DepthStencilState;
      *materialReplaySafe=opaque_replay_candidate(source) && noInstanceId(source.VS) &&
          vs.hasVertexPosition() && vs.hasClipDistance() && !vs.hasInstanceId() &&
          ps.hasReplayPixelInputs() && d.DepthWriteMask==D3D12_DEPTH_WRITE_MASK_ALL &&
          (!d.StencilEnable || (d.FrontFace.StencilFunc==D3D12_COMPARISON_FUNC_ALWAYS &&
                                d.BackFace.StencilFunc==D3D12_COMPARISON_FUNC_ALWAYS)) &&
          (canReplay || (!ps.hasWaveOnly() && !ps.hasWaveDiscard()));
    }
    return Status::Ok;
  } catch (...) {
    variant.Reset();
    return Status::RewriteFailed;
  }
}

}  // namespace core::native_id_shader

