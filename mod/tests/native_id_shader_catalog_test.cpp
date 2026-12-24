// Offline qualification of the actual game-cache shader pairs. The PSO,
// descriptor bindings and draw ownership still have to be checked at runtime.
#include "core/native_id_shader.cpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <sstream>
#include <tuple>

using namespace core::native_id_shader;

namespace {
struct Shader {
    std::string status;
    Module module;
    std::string originalBody;
    bool noInstance = false;
    std::map<std::pair<UINT, UINT>, std::string> rewrites;
};

std::string body(Text ir, bool removeInstrumentation = false) {
    std::string result;
    bool inside = false;
    while (!ir.empty()) {
        const auto end = ir.find('\n');
        const auto line = trim(ir.substr(0, end));
        const auto code = trim(line.substr(0, line.find(';')));
        if (code.starts_with("define ")) inside = true;
        if (inside && !code.empty() &&
            (!removeInstrumentation || code.find("%cvdc.") == Text::npos)) {
            result += code;
            result += '\n';
        }
        if (code == "}") inside = false;
        if (end == Text::npos) break;
        ir.remove_prefix(end + 1);
    }
    return result;
}

class Catalog {
public:
    explicit Catalog(std::filesystem::path location) : directory(std::move(location)) {}

    bool initialize() { return dxc.initialize(); }

    Shader& get(const std::string& hash, bool vertex, UINT targets, bool material = false) {
        const auto key = std::make_tuple(hash, vertex, targets, material);
        const auto [it, created] = shaders.try_emplace(key);
        auto& shader = it->second;
        if (!created) return shader;
        std::ifstream input(directory / (hash + ".dxil"), std::ios::binary);
        const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
        const D3D12_SHADER_BYTECODE code{bytes.data(), bytes.size()};
        if (bytes.empty()) shader.status = "missing_container";
        else if (!supportedContainer(code, vertex)) shader.status = "container_rejected";
        else {
            ComPtr<IDxcBlobUtf8> text;
            if (!dxc.disassemble(code, text)) shader.status = "disassembly_failed";
            else if (!shader.module.inspect(text.Get(), vertex, targets, material)) shader.status = "inspection_rejected";
            else {
                shader.status = "inspected";
                shader.originalBody = body(Text(text->GetStringPointer(), text->GetStringLength()));
                shader.noInstance = vertex && noInstanceId(code);
            }
        }
        return shader;
    }

    const std::string& rewrite(Shader& shader, bool vertex, UINT linkRow, UINT targets) {
        const auto [it, created] = shader.rewrites.try_emplace({linkRow, targets});
        auto& status = it->second;
        if (!created) return status;
        Module copy = shader.module;
        const auto ir = copy.rewrite(vertex, linkRow, targets);
        if (ir.empty()) status = "signature_capacity";
        else if (body(ir, true) != shader.originalBody) status = "original_body_changed";
        else {
            ComPtr<IDxcBlob> binary;
            status = dxc.assemble(ir, binary) ? "validated" : "validator_rejected";
        }
        return status;
    }

private:
    Dxc dxc;
    std::filesystem::path directory;
    std::map<std::tuple<std::string, bool, UINT, bool>, Shader> shaders;
};

bool replayInputs(const Shader& vs, const Shader& ps) {
    return vs.noInstance && vs.module.hasVertexPosition() && vs.module.hasClipDistance() &&
           !vs.module.hasInstanceId() && ps.module.hasReplayPixelInputs();
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "Usage: catalog_test shader-directory pairs.tsv results.tsv\n";
        return 2;
    }
    Catalog catalog(argv[1]);
    if (!catalog.initialize()) return 2;
    std::ifstream input(argv[2]);
    std::ofstream output(argv[3]);
    if (!input || !output) return 2;
    output << "vs\tps\ttargets\tfamilies\tvs_inspection\tps_inspection\tid_rewrite\treplay_shader_contract\tdepth_contract\tmaterial_diagnostic_contract\tdiscard\twave\thair_exact_depth\twave_coverage_independent\twave_overlay_compatibility\n";
    std::string line;
    size_t count = 0;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        std::string vsHash, psHash;
        UINT targets, families;
        if (!(row >> vsHash >> psHash >> targets >> families) || vsHash.size() != 32 || psHash.size() != 32) return 3;
        // Family bits: GBuffer/hair solid, depth, material diagnostics.
        auto& vs = catalog.get(vsHash, true, 0);
        auto& ps = catalog.get(psHash, false, targets);
        const bool inspected = vs.status == "inspected" && ps.status == "inspected";
        const bool replay = inspected && replayInputs(vs, ps);
        const bool hair = ps.status == "inspected" && ps.module.hasSolidHairCoverage();
        const bool wave = ps.status == "inspected" && (ps.module.hasWaveOnly() || ps.module.hasWaveDiscard());
        const bool independentWave = wave && ps.module.hasIndependentWaveCoverage();
        const bool overlay = wave && ps.module.hasVerifiedWaveOverlay();
        const auto discards = ps.status == "inspected" ? ps.module.discardCount() : 0u;
        std::string id = "outside_id_pass";
        std::string replayStatus = "outside_replay_pass";
        if (families & 1u) {
            if (targets != 3 && targets != 4) id = replayStatus = "unsupported_target_count";
            else if (!inspected) id = replayStatus = "inspection_rejected";
            else {
                const auto linkRow = (std::max)(vs.module.linkRows(true), ps.module.linkRows(false));
                const auto& vertex = catalog.rewrite(vs, true, linkRow, targets);
                const auto& pixel = catalog.rewrite(ps, false, linkRow, targets);
                if (vertex == "validated" && pixel == "validated") id = "validated";
                else id = "vs_" + vertex + "+ps_" + pixel;
                if (!replay) replayStatus = "replay_inputs_rejected";
                else if (ps.module.hasConservativeDepth() && !hair) replayStatus = "conservative_depth_rejected";
                else if (ps.module.hasWaveDiscard() && !independentWave && !overlay) replayStatus = "wave_coverage_not_proven";
                else replayStatus = "candidate_runtime_pso_required";
            }
        }
        std::string depth = "outside_depth_pass";
        if (families & 2u) {
            if (targets) depth = "unsupported_target_count";
            else if (!replay || ps.module.hasConservativeDepth() || wave || discards < 1 || discards > 2)
                depth = "inspection_or_depth_contract_rejected";
            else depth = "candidate_runtime_pso_required";
        }
        std::string material = "outside_material_diagnostic_pass";
        if (families & 4u) {
            if (targets != 1 && targets != 3 && targets != 4) material = "unsupported_target_count";
            else {
                auto& materialPs = catalog.get(psHash, false, targets, true);
                if (vs.status != "inspected" || materialPs.status != "inspected" || !replayInputs(vs, materialPs))
                    material = "inspection_or_inputs_rejected";
                else material = "requires_material_class_and_runtime_pso";
            }
        }
        output << vsHash << '\t' << psHash << '\t' << targets << '\t' << families << '\t'
               << vs.status << '\t' << ps.status << '\t' << id << '\t' << replayStatus << '\t'
               << depth << '\t' << material << '\t' << discards << '\t' << wave << '\t' << hair
               << '\t' << independentWave << '\t' << overlay << '\n';
        if (++count % 1000 == 0) std::cout << "Processed " << count << '\n';
    }
    if (!input.eof() || !output) return 4;
    std::cout << "Catalog pairs processed: " << count << '\n';
    return count ? 0 : 5;
}
