# REDGraph jako część moda

Aktualną gotowość funkcji i kolejne kroki opisuje [STATUS.md](../STATUS.md).
Ścieżki `reports/` oznaczają lokalne archiwum eksperymentów.

## Historyczna baza i przypięcie

Od kolektora 0.5.0 jedna paczka zawiera kolektor oraz nasz build hosta REDGraph.
Kolektor 0.24.2 tworzy jeden bufor roboczy D32S8 i pulę wpisów
piksel/NPC, porównywaną na GPU z głębią sceny w maskę instancji. Zachowuje oryginalne VS/PS,
maskę natywną i odwzorowanie po DLSS. JSON 28, mask API 6, skinning API 9. Pokrycie materiałów
pozostaje częściowe; stany PSO pominięć są opisane szczegółowo. Etap masek
widocznych NPC został zaakceptowany dla PoC 2026-11-09 po próbie w grze.

Jedynym źródłem wersji zależności jest
`mod/third_party/REDGraph/UPSTREAM.json`:

- upstream: https://github.com/dimkatet/REDGraph.git;
- wersja: 0.6.0;
- commit: `29b7799e434101d5d6341eec4a609093bdd76e2a`;
- build integracji: `0.6.0+cvdc.24`;
- ABI identyfikacji buildu: 2; API właścicieli instancji: 1; API masek: **6**; skinning API: 7;
- wspólny RED4ext.SDK: `671b27661ad58c3d86cd8b3d1760fdb227c47f28`.

Źródła są zwykłymi plikami w repozytorium, bez submodułu i wewnętrznego .git.
Skopiowano wszystkie 102 pliki śledzone przypiętego upstream. Zachowano oryginalną
licencję MIT, dokumentację i materiały upstream; jego przykłady i self-testy są
wyłączone we wspólnym buildzie i nie wchodzą do paczki. Nie powstaje nowy projekt
Python. Przy czystej konfiguracji CMake pobiera tylko przypięty RED4ext.SDK.
REDGraph nie jest pobierany z sieci ani utrzymywany równolegle w build/_deps.

## Zmiany względem upstream — rewizja cvdc.1

1. Dodany manifest UPSTREAM.json.
2. include/rg_host.h i src/core/host.cpp: osobny eksport `rg_cvdc_get_build(abi)`.
   Zwraca rekord o stałym układzie C z rozmiarem, ABI, build_id, commitem,
   rewizją i wersją API masek. Rekord/napisy są tylko do odczytu i żyją tak długo
   jak moduł. Nie zmieniono układu rg_host ani API v1 używanego przez inne mody.
3. src/plugin.cpp: log identyfikacji naszego buildu.
4. CMakeLists.txt: kopiowanie licencji i manifestu obok DLL przy wspólnym buildzie.

Nie zmieniano hooków, rejestru proxy, shaderów gry, limitów ani renderowania.
To przygotowanie utrzymania i dystrybucji, nie rozwiązanie mapowania instancji.

Kolektor sprawdza osobny eksport, ABI, rozmiar rekordu, dokładny build_id,
commit, rewizję i wersję API masek, zanim zarejestruje przechwytywanie. Zastąpienie
hosta oficjalnym DLL lub niezgodnym wydaniem wyłącza przechwytywanie z komunikatem
`Capture disabled: incompatible REDGraph build`. Nie zgadujemy zgodności po nazwie
pliku lub samym numerze 0.6.0. `capture.json` zapisuje zweryfikowaną tożsamość hosta.
To kontrola zgodności zadeklarowanego kontraktu, nie kryptograficzny podpis DLL.

## Visual Studio i terminal

Otwórz `mod/CyberpunkVisionDataCollector.slnx`. Są w nim dwa projekty:

- REDGraph.vcxproj — źródła hosta z third_party/REDGraph;
- CyberpunkVisionDataCollector.vcxproj — kolektor, zależny od projektu REDGraph.

Oba projekty delegują kompilację do jednego CMake/Ninja Multi-Config w
`mod/build/windows-x64`. Nie generujemy dodatkowych solucji w build/.
Pełny build solucji Debug buduje oba DLL; Release buduje oba i tworzy ZIP.
Budowanie samego projektu REDGraph buduje hosta, a nie pełną paczkę.
Główne wydanie budujemy przez solucję lub target/preset Release kolektora.

Z terminala **Developer PowerShell for VS, x64**, w katalogu mod:

```powershell
cmake --preset windows-x64
cmake --build --preset debug
cmake --build --preset release
```

CMake jest wspólną konfiguracją. Targety: redgraph, CyberpunkVisionDataCollector,
cvdc_build (oba DLL), cvdc_release (oba DLL i ZIP). CPACK korzysta z jawnych reguł
install; nie archiwizuje dowolnej zawartości katalogu build. cvdc_release uruchamiaj
w konfiguracji Release. Build Debug nie jest paczką do instalacji.

Wyniki:

```text
mod/build/windows-x64/bin/
    CyberpunkVisionDataCollector-0.24.2.zip
    Release/
        red4ext/plugins/
            CyberpunkVisionDataCollector/
                CyberpunkVisionDataCollector.dll
                RED4ext.SDK.LICENSE.md
                REDGraph.API.LICENSE.md
            REDGraph/
                REDGraph.dll
                LICENSE
                UPSTREAM.json
```

Symbole i biblioteki importu leżą poza drzewem Release. Narzędzia kompilacji,
przykłady, self-test DLL, dane gry i lokalne ustawienia nie wchodzą do ZIP-a.
CET UI upstream nie jest wymagany przez kolektor i nie jest pakowany w tym etapie;
istniejące pliki UI i ustawienia użytkownika pozostają nietknięte.

## Instalacja i sprawdzenie

Wymagany jest zainstalowany RED4ext. Nie trzeba osobno instalować REDGraph:
wymagany host znajduje się w tej samej paczce co kolektor.

Przy zamkniętej grze zainstaluj cały ZIP przez Vortex i wykonaj Deploy albo
wypakuj jego zawartość do katalogu gry. Nie kopiuj tylko DLL kolektora.
W procesie może działać jeden REDGraph.dll: nasza paczka zastępuje host w
`red4ext/plugins/REDGraph/REDGraph.dll`. Jeżeli oficjalny REDGraph jest osobnym
modem w Vortex, ustaw konflikt tego pliku na korzyść paczki kolektora. Po jej
wyłączeniu przywróć oficjalny host dla pozostałych modów, jeżeli go potrzebują.
Nie instaluj drugiego hosta pod zmienioną nazwą ani w drugim katalogu.

Paczka nie zawiera REDGraph.ini i nie nadpisuje istniejących ustawień. Sam host
może zapisywać ustawienia w trakcie działania zgodnie z zachowaniem upstream.
Zachowanie publicznego API nie zastępuje próby współpracy z innymi modami.

Po uruchomieniu oczekujemy:

- log REDGraph: `CVDC host build=0.6.0+cvdc.9`, commit i `mask_api=6`;
- log kolektora: `REDGraph build verified: 0.6.0+cvdc.9`;
- po F8: `RGB/depth capture saved` i cztery znaczniki GPU;
- capture.json: schemat 18, obiekt redgraph z prawidłowym commitem,
  rewizją 6, instance_owner_api_version=1, mask_api_version=4 i runtime_identity_verified=true.

Lokalizacja danych nadal wynika z Windows LocalAppData. Instalacji gry ani danych
użytkownika nie zmieniamy przez build. Nowego hosta trzeba sprawdzić w grze;
kontrola eksportów i kompilacja nie potwierdzają poprawności runtime.

## Aktualizowanie i utrzymanie

Nie zmieniaj bazy upstream przy okazji innego zadania. Najpierw uzgodnij zmianę,
porównaj nowy commit z przypiętą bazą i przenieś tylko świadomie zaakceptowane
zmiany. Zaktualizuj snapshot, manifest, opis różnic i wersję kolektora/paczki.
Rewizja CVDC identyfikuje wydane zmiany hosta. Zmiana układu rekordu build-info
wymaga nowego ABI; wersja API masek wzrośnie dopiero przy rzeczywistej implementacji.

Po aktualizacji sprawdź oba buildy, eksporty, zawartość paczki, rozpoznanie wersji
oraz przechwycenie w grze. Przy zmianach renderera także maski/materialy i inne
mody zależne od hosta. Nie dodajemy nowych automatycznych testów bez uzgodnienia.
Usuwaj własne zastąpione ZIP-y i pozostałości poprzedniej ścieżki zależności;
nie usuwaj przechwyceń użytkownika ani niezwiązanych lokalnych plików.

## Weryfikacja przygotowanego układu — 8 listopada 2026

Zbudowano oba projekty w Debug i Release przez wersjonowaną solucję MSBuild.
Po usunięciu starej pobieranej zależności ponowiono konfigurację i preset Release
bezpośrednio z Developer PowerShell. Paczka powstała automatycznie przez CPack.
Zawiera dokładnie dwa DLL i cztery pliki licencyjne/proweniencji; payload
odpowiada drzewu Release, bez PDB, INI, przykładowych i testowych DLL.

Porównano 102 pliki snapshotu z czystym przypiętym checkoutem przed jego usunięciem.
Różnice dotyczą wyłącznie czterech plików opisanych wyżej; dodatkowy plik to manifest.
Załadowano DLL hosta w osobnym procesie kontrolnym i wywołano eksport build-info:
ABI 1 zwraca prawidłowy build/commit/rewizję i mask_api=0, a nieznane ABI jest odrzucane.
Nie uruchamiano przy tym RED4ext Main ani gry. Sprawdzono eksporty obu DLL.

Kompilacja zakończyła się bez błędów. Dwa istniejące wywołania std::filesystem::u8path
w kodzie upstream (shader_reload.cpp i readback.cpp) generują ostrzeżenia C4996/STL4021
w C++20; nie zmieniano ich ani nie ukrywano ostrzeżeń w tym zadaniu.
Nie dodano testów automatycznych. Nadal wymagana jest próba paczki w grze:
rozpoznanie hosta, F8 oraz współpraca z używanymi modami.

## Właściciele instancji — rewizja cvdc.2 / kolektor 0.6.0

### Zaimplementowany przepływ

1. Podczas istniejącego setup/ctor proxy zapisujemy powiązanie skinned proxy →
   komponent → encja, z własnym 64-bitowym owner_generation. Osobna dynamiczna
   mapa nie zależy od zapełnienia 4096 slotów publicznej subskrypcji proxy.
   Dtor usuwa wpis przed zwolnieniem proxy. Nie podnoszono limitu starej tabeli.
2. Nowy hook appendu odczytuje właściciela bieżącego rekordu geometrii przed
   wywołaniem oryginału. Sprawdza proxy index w rekordzie i we wpisie batch +0x50.
   To powiązanie jednego appendu, a nie przypisanie całej partii do ostatniego proxy.
3. Po appendzie sprawdzamy rzeczywisty przyrost licznika bufora. Zachowujemy
   osobne zakresy dla transformacji 48 B i rozszerzonych danych 64 B, wraz z
   klatką silnika, klatką hosta i generacją partii. Reallokacja tablicy nie
   zmienia logicznych indeksów. Niespójny przyrost unieważnia mapowanie.
4. Hooki DrawMesh48/64 ustawiają tylko kontekst CPU bieżącej partii.
   DrawSingle ustawia bezpośredniego właściciela z bieżącego rekordu, bez
   zgadywania zawartości nieistniejącej partii. Po faktycznym
   GpuApi draw, przy niepominiętym PSO, passes.cpp udostępnia mapę właścicieli
   przez nowy callback. Weryfikujemy liczby instancji, aktualność i generację
   właściciela; dodajemy rzeczywisty draw.start_instance do indeksów zakresów.
   Zmiana GPU state, shaderów i oryginalnych argumentów nie jest częścią etapu.
5. Po flushu usuwamy dane partii; nowe użycie zerowego zakresu dostaje nową
   generację. Dane nie przechodzą pomiędzy klatkami. Wpis częściowo nieznany
   pozostaje nieznany — nie przypisujemy mu sąsiedniego właściciela.

Nowe źródła: src/core/instance_owners.cpp/.hpp oraz engine_250.hpp.
Punkty 2.5: append 0x335544 (wywołanie 0x335324), flush 0x3353d8,
DrawMesh48 0x335900, DrawMesh64 0x333c80, DrawSingle 0x3335d8. Zweryfikowano lokalny PE
(TimeDateStamp 0x6ad55daf, SizeOfImage 0x581b000), dezasemblację i miejsca wywołań.
Append ma batch w piątym argumencie stosowym; Draw48 ma pięć argumentów,
Draw64 cztery, DrawSingle pięć, flush jeden. Hooki są zakładane dopiero po kontroli PE,
20-bajtowych sygnatur i bezpośrednich call sites. Niezgodność lub konflikt
hooka wyłącza tę funkcję; częściową instalację nowych hooków wycofujemy.
engine_231.hpp zachowuje upstream; nowe stałe i sygnatury należą do engine_250.hpp.

Pozostałe zmiany hosta: mesh_proxy.cpp (lifetime właścicieli), passes.cpp
(rzeczywiste drawy), rg_host.h/host.cpp/internal.hpp (dopisane API i lifecycle),
render_flow.cpp (odczyt zweryfikowanego kontekstu wątku Process) i gpu_assets.cpp
(tani odczyt licznika hosta bez kosztownego vram_stats dla każdego appendu).
CMake dodaje nowy moduł; projekt VS REDGraph pokazuje go przez istniejący wildcard.

### API i niepewność

Dopisano na końcu rg_host trzy funkcje, bez zmiany rg_draw_info ani wcześniejszych pól:
instance_owner_subscribe, instance_owner_window i instance_owner_status.
Prototyp obsługuje jednego subskrybenta, z kontrolą modułu właściciela. Okno zaczyna
się od następnej klatki hosta. Poza nim hooki nie zbierają zakresów instancji.
Callback otrzymuje rg_owned_draw i pożyczoną tablicę rg_instance_owner ważną wyłącznie
podczas wywołania. Adresy są kluczami chwilowego powiązania, nie trwałymi ID.

Flagi rg_owned_draw.flags:

| Bit | Znaczenie |
| ---: | --- |
| 1 | brak rozpoznanego kontekstu partii |
| 2 | niezgodna liczba lub zakres instancji |
| 4 | co najmniej część właścicieli nieznana |
| 8 | widok nieustalony; view=null w JSON |
| 16 | dane partii z innej klatki |
| 32 | przekroczony ochronny budżet zakresów |
| 64 | nierozpoznana rozpiska draw indirect |
| 128 | błąd odczytu metadanych |
| 256 | błąd zbierania/źródła danych |
| 512 | hooki niedostępne (status całego okna) |

view/node pochodzą z kontekstu aktualnego Process. Gdy draw pochodzi wyłącznie
z odziedziczonego kontekstu joba, nie zgadujemy widoku: view=null i flaga 8.
Publiczna mapa właścicieli może być kompletna dla konkretnego drawu, ale pełne
pokrycie wszystkich ścieżek NPC nie jest deklarowane. Morph heads, distant crowd,
nierozpoznane draw indirect pozostają niepotwierdzone. DrawSingle używa
bezpośrednio rekordu, z kontrolą liczby instancji, klatki i generacji właściciela. Również draw
w cieniu nie jest dowodem widoczności w RGB. mask_api_version nadal wynosi 0.

Na metadane zakresów ustawiono ochronny budżet 8 MiB na aktywny wątek hosta
oraz 8 MiB zakresów w kolektorze, z osobnym ograniczeniem liczby zapisanych drawów.
To budżety danych CPU dla pojedynczego okna, nie maksymalna liczba NPC.
Przekroczenie jest jawnie raportowane; wynik nie staje się wtedy kompletny.

### Powiązanie z naszym przechwyceniem

F8 na wątku gry robi snapshot sesyjnych ID NPC i utrzymuje silne uchwyty encji,
aby adres nie został w tym czasie użyty dla innej postaci. Callback renderowania
nie dereferencjonuje encji ani komponentów. Mapuje klucze do przygotowanych ID.
Nowo pojawiająca się encja bez ID z tego snapshotu pozostaje nieprzypisana.
Uchwyty zwalnia ponownie wątek gry, po zamknięciu okna albo anulowaniu.

Przechwycenie czeka do pierwszej pełnej klatki po F8. Callback RGB wybiera klatkę,
a zamknięcie okna i snapshot drawów następują dopiero po potwierdzeniu fence
oraz czterech kopii GPU. Kolektor zatrzymuje tylko dane z wybranej klatki;
inne klatki nie są do niej dopisywane. Host frame i engine frame to różne liczniki.
Brak drawów wybranej klatki albo niedostępne hooki są raportowane w metadanych;
nie blokują dotychczasowego zapisu RGB/depth.

capture.json ma schemat 7 i obiekt instance_owners: status, flagi, kompletność,
klatkę, statystyki i drawy z zakresami. Zakres zawiera absolutny first_instance,
instance_count, owner_generation, opcjonalny publiczny proxy_handle, mesh_hash
oraz npc_id (null, jeśli nie przypisano NPC). Adresów CPU nie zapisujemy.
proxy_handle może być 0 mimo poprawnego owner_generation, jeśli publiczna tabela
proxy jest pełna. unknown nie znaczy zasłonięty. visibility_evaluated=false i
coverage_complete=false pozostają jawne. Suma liczby drawów nie jest liczbą
widocznych NPC, a unique_npc_count obejmuje powiązane drawy również innych passów.

Kod kolektora: game_collector.cpp/.hpp (ID i uchwyty), render_collector.cpp/.hpp
(callback i snapshot), frame_readback.cpp/.hpp (wybór klatki i zamknięcie po GPU),
capture.cpp (JSON/log i dokładny rozmiar metadanych przy sprawdzaniu dysku),
plugin.cpp (zwalnianie uchwytów na wątku gry). Nie dodano klas ani osobnych narzędzi.

### Próba w grze

Zainstalować cały ZIP 0.6.0, zawierający host 0.6.0+cvdc.2. Po wczytaniu gry
sprawdzić log hosta: Instance owners: 2.5 append/flush/draw-48/draw-64/draw-single hooks attached.
Gdy sygnatury lub wymagane hooki są niedostępne, oczekiwać jawnej informacji
zamiast fałszywego powiązania.

W zwykłej scenie z dwoma NPC nacisnąć F8, następnie powtórzyć podczas animacji
postaci oraz po odejściu/powrocie (streaming). Jeśli da się wybrać dwie postacie
o podobnym wyglądzie, sprawdzić rozdzielenie różnych npc_id przy tym samym mesh_hash.
Nie jest wymagane, żeby silnik rzeczywiście połączył je w jeden draw; jeśli tak
zrobi, zakresy muszą mieć osobnych właścicieli i rozłączne indeksy.

W logu kolektora jest Draw-owner capture; w capture.json sprawdzić:

- redgraph.build_id=0.6.0+cvdc.2, instance_owner_api_version=1, mask_api_version=0;
- available=true, observed_host_frame zgodny z host_frame przechwycenia;
- truncated=false i status_flags=0;
- niezerowe npc_range_count oraz unique_npc_count, sensowne generacje i zakresy;
- flags=0 tylko przy kompletnym powiązaniu i ustalonym widoku; unknown pozostaje
  jawne. Zakresy muszą mieścić się w przedziale draw.start_instance do
  draw.start_instance+instance_count.

Przesłać logi hosta i kolektora oraz capture.json. Ten build nie rysuje masek
ani ramek widoczności. Ukończona kompilacja nie potwierdza jeszcze poprawności
powiązań w grze; nie zamykamy tego warunku samymi licznikami adresów.

### Weryfikacja wydania 0.6.0

Debug i Release skompilowano przez dwuprojektową solucję. Sprawdzono eksporty
obu DLL, rekord build-info cvdc.2, odrzucenie nieznanego ABI identyfikacji i
zgodność sześciu plików ZIP-a z drzewem Release. Sprawdzono sygnatury i call sites
w lokalnym EXE 2.5; nie uruchamiano natywnych hooków poza grą. Dwa ostrzeżenia
upstream o u8path pozostały; nowe źródła kompilują się bez ostrzeżeń.
Nie dodano testów automatycznych ani skryptów roboczych do repozytorium.
Po potwierdzeniu nowej paczki usunięto poprzedni własny ZIP 0.5.0 i jego staging
CPack. Instalacja gry oraz dane użytkownika pozostają nietknięte.
Poprawność powiązań runtime wymaga opisanej wyżej próby w grze.

## Wynik próby właścicieli instancji — 8 listopada 2026, sesja 22:20:40

Odczytano oba logi sesji oraz przechwycenia z 22:25:13, 22:25:18 i 22:25:21
(dwa ostatnie przesłane przez użytkownika, pierwsze wskazane w logu i metadanych).
Host cvdc.2 przeszedł kontrolę wersji, wszystkie pięć nowych hooków zostało
założonych, działały setup skinned oraz ctor/dtor proxy. Trzy przechwycenia
zostały opublikowane z potwierdzeniem czterech kopii GPU i bez błędów owner API.

| Czas | Klatka hosta | Drawy | Zakresy NPC | Sesyjne ID NPC |
| --- | ---: | ---: | ---: | --- |
| 22:25:13 | 86325 | 1106 | 99 | 499, 501, 511 |
| 22:25:18 | 86742 | 1114 | 113 | 499, 501, 511 |
| 22:25:21 | 87003 | 1139 | 101 | 499, 501, 511 |

We wszystkich próbach: available=true, truncated=false, status_flags=0.
Niezależnie sprawdzono uporządkowanie i rozłączność zakresów, ich granice
względem start_instance/instance_count oraz sumę mapped_owner_instances.
Nie znaleziono naruszeń. Wszystkie zakresy przypisane do NPC mają flags=0,
view=0 i host_frame zgodny z przechwyceniem. W tej sesji odpowiadają im też
zgodne liczniki engine_frame; nie utożsamiamy ogólnie domen obu liczników.

Generacje właścicieli nie zmieniają przypisanego NPC ID pomiędzy próbami.
Siatka mesh_hash=742673908825229339 występuje dla NPC 501 i 511 z odrębnymi
właścicielami. Dowodzi to, że przypisanie nie jest wykonywane po samym zasobie
siatki. Zaobserwowano także wieloinstancyjne drawy rozdzielone na kilku
właścicieli, lecz multi_npc_draw_count=0: dwóch różnych NPC w jednej partii
nie zaobserwowano i tego szczególnego przypadku nie uznajemy za sprawdzony.

Liczne flags=4/5 dotyczą drawów bez znanego właściciela skinned lub bez
obsługiwanej partii. To oczekiwany niepełny zakres tego etapu, nie dowód,
że NPC jest zasłonięty. W drugiej przesłanej próbie 63 drawy mają view=null;
żaden z nich nie zawiera przypisanego NPC. Wszystkie trzy znane ID pochodzą
z drawów z ustalonym widokiem. Zliczane są różne passy renderera, w tym
potencjalnie cienie; 3 ID nie oznaczają 3 widocznych postaci w RGB.

Ocena: pierwszy etap mapowania ciała/ubrań skinned działa w sprawdzonej sesji
i dostarcza rzeczywiste zakresy do następnego etapu próbnej maski jednego NPC.
Pełne pokrycie morph heads/tłumu, mieszana partia wielu NPC, wymiana wyglądu,
streaming/reuse oraz poprawność maski pikseli nie zostały jeszcze potwierdzone.
coverage_complete=false i visibility_evaluated=false pozostają prawidłowe.
Sprawdzenie objęło dane i logi użytkownika; agent nie uruchamiał gry.
Nie zmieniano kodu, buildu ani danych przechwyceń, nie dodano testów lub skryptów.


## Próbna maska jednego NPC — kolektor 0.7.0 / cvdc.3

Zakres zatwierdzony przez użytkownika: jedna częściowa maska materiałów opaque,
razem z obiema parami RGB/depth tej samej klatki, pominięcia jawnie w JSON.
Nowy kontrakt mask_api_version=1 jest dopisany na końcu rg_host, bez przesuwania
istniejących pól. Build ID: 0.6.0+cvdc.3; baza upstream i SDK bez zmian.

### Pliki i przebieg

- `src/core/instance_mask.cpp/.hpp` w źródłach REDGraph: audytowane listy shaderów,
  własne zasoby R32_UINT/D32_FLOAT, replay i przywracanie stanu, pominięcia.
- `pso_patch.cpp`: przekazanie deskryptora PSO; głęboka kopia VS/layout/root signature
  jedynie dla dopuszczonych stanów. Klon powstaje dopiero dla wybranego NPC.
- `passes.cpp`, `instance_owners.cpp`: rzeczywisty kontekst draw i istniejące,
  zweryfikowane zakresy instancji. Wyłącznie RenderElements, view 0, pewny owner,
  zwykłe draw indexed. Cienie i MarkTransparentReflection nie tworzą maski.
- `host.cpp`, `include/rg_host.h`: enable/arm/begin/seal/snapshot/cancel i dopisane ABI.
- Kolektor `game_collector.cpp`: wybór NPC według środka projekcji reference bounds.
  Bounds służą jedynie wyborowi. Wybór może trafić w osobę zasłoniętą — wtedy maska
  powinna być pusta. Encje są przypięte silnymi uchwytami istniejącego przechwycenia.
- `frame_readback.cpp`: clear po StartRender, replay przed natywnym capture,
  seal obok RGB/depth przed upscalingiem; dwa dodatkowe readbacki i sześć markerów.
- `capture.cpp`: `npc_mask.dds`, obiekt `npc_mask`, atomowy zapis i lista sprzątania.
- Wspólny CMake: kompilacja wbudowanego PS przez DXC na etapie budowania hosta.
  Żaden kompilator ani shader gry nie jest dystrybuowany.

Zasoby maski są oddzielone od celów gry. Powtarzamy oryginalne drawy wybranego
NPC z ich VS, animacją, VB/IB, root arguments, viewportem i scissorem. Zmieniamy
wyłącznie PSO i OM targets; oba wracają do poprzednich wartości po każdym draw.
Śledzimy OMSetRenderTargets, RSSetViewports, Reset, ClearState i zakresy GPU query.
Nieznane cele, inny viewport niż pełna natywna rozdzielczość lub aktywne query
powodują jawne pominięcie. Pierwszy nierozpoznany draw nigdy nie zgaduje stanu.

Bufor etykiet jest czyszczony do 0, a reversed-Z NPC do 0, w osobnym node po
StartRender, przed grupami sceny. Rozdzielczość pochodzi z cb12 row 27 i musi
zgadzać się z rzeczywistym natywnym depth przy seal. Inny frame/rozmiar/błąd zasobów
odrzuca całe przechwycenie. Brak celu lub obsługiwanych drawów może dać pustą maskę,
ale JSON rozróżnia te przypadki. Drawy nagrywane zbyt późno są jawnie pomijane.

Po fence i wszystkich sześciu markerach worker porównuje własny depth NPC z
`pre_dlss/depth.dds` piksel w piksel. Zachowuje etykietę 1 tylko dla dodatnich,
skończonych wartości w (0,1] spełniających
`abs(npc_depth-scene_depth) <= max(4*ULP(scene_depth), 1e-8)`.
To początkowa tolerancja numeryczna wymagająca walidacji krawędzi; nie jest
wcześniejszym diagnostycznym progiem 1% i nie wyznacza odległości w metrach.

### Materiały i ograniczenia

Przeanalizowano offline DXC -dumpbin wszystkie 91 PS i 69 VS z RenderElements
w dostarczonym graph-003, w obu lokalnych cache gry 2.5. 31 PS bez discard/demote,
SV_Depth, SV_Coverage, SV_StencilRef ani zapisów UAV dopuszczono; 60 odrzucono.
69 VS sprawdzono pod kątem zapisów UAV. Zachowujemy wyłącznie identyfikatory HASH,
bez skopiowanego bytecode gry. Nowe/modowane/nierozpoznane hashe pozostają pominięte.
Brak PS jest dopuszczony jako depth-only bez wycinania pikseli, o ile VS i stan
spełniają pozostałe warunki. PSO wymaga m.in. braku blendingu/alpha-to-coverage,
MSAA, depth bias, testu stencil ograniczającego pokrycie, tessellation i GS.

Metadane pominięć: draw_id, mesh_hash, ps_hash, vs_hash, instances, reason i
material_name=null. Nie znamy nazwy template ani slotu materiału i nie zgadujemy.
Przyczyny odróżniają m.in. shader alpha/depth, nieznany shader, stan PSO,
niepewny owner, nieśledzone cele/viewport, query, spóźnione nagrywanie i błąd PSO.

Morfowane głowy, crowd i właściciele spoza obecnego mapowania nie są pokryci.
Hair, alpha-test, dissolve oraz przezroczystość nie są odtwarzane.
`coverage_complete=false` i `ground_truth_validated=false` pozostają obowiązkowe.
Brak pominięć na liście nie jest dowodem pełnej sylwetki. Nie jest to jeszcze
filtr wszystkich NPC ani maska w rozdzielczości po DLSS. Maska dotyczy pre_dlss;
obie pary obrazów nadal pochodzą z tego samego host frame.

Limity prototypu: 64 MiB kopii deskryptorów, 4096 klonów PSO, 32768 wpisów
identyfikacji, 4096 rekordów pominięć (overflow jawny), 128 MiB własnych tekstur
oraz wspólny limit sześciu readbacków 512 MiB. Nie zmieniamy limitów upstream.
Pierwsze użycie PSO może chwilowo przyciąć grę podczas kompilacji klonu.

### Instalacja i próba w grze

Przy wyłączonej grze zainstaluj cały ZIP 0.7.0 z obu DLL. W Vortex rozstrzygnij
konflikt REDGraph na korzyść tej paczki. Nie mieszaj hosta cvdc.2 z kolektorem 0.7.0.

1. Ustaw jednego NPC blisko środka kadru, wciśnij F8. Sprawdź, że RGB/depth nadal
   się zapisują oraz że jest `npc_mask.dds` obok `capture.json`.
2. Porównaj maskę z `pre_dlss/rgb.dds`, następnie częściowo zasłoń tego NPC
   ścianą/obiektem i wykonaj nowe F8. W obszarze przeszkody maska ma być 0.
3. Zrób próbę podczas ruchu NPC/kamery. DLSS, motion blur i FG mogą zostać włączone.

Maska jest DDS R32_UINT: 0=tło, 1=NPC; npc_id w JSON to sesyjny identyfikator
wybranego NPC. W przeglądarce tekstur wybierz kanał R jako integer z zakresem 0–1;
normalizacja względem pełnego zakresu uint32 może pokazać niemal czarny obraz.
Nie dopisujemy maski po DLSS przez zgadywane skalowanie.

W JSON sprawdź npc_mask: status, npc_id, replayed_ranges, skipped_ranges,
candidate_pixels, visible_pixels, depth_disagreement_pixels i omissions.
Log kolektora zawiera jedną linię podsumowania `NPC mask:`; brak plików oznacza
potrzebę sprawdzenia błędu całego przechwycenia w tym logu.

### Weryfikacja tego wydania

Build solucji Release i Debug przeszedł. Sprawdzono tożsamość gotowego DLL
0.6.0+cvdc.3 przez eksport build-info (w tym odrzucanie obcych ABI) oraz CRC i
zgodność wszystkich sześciu plików ZIP-a z drzewem Release. Host API poprawnie
pozostaje niedostępne poza RED4ext Load; replay nie został wykonany poza grą.
Usunięto ZIP 0.6.0 i tymczasowe pliki audytu shaderów. Nie przeprowadzono próby w grze;
zgodność pikseli, pełne zachowanie przy modowanych materiałach i krawędzie
zasłonięć pozostają do sprawdzenia przez użytkownika.


## Synchronizacja GPU i maska po DLSS — 0.8.0 / cvdc.4

Zastępuje mechanizm zamykania i ścieżki zapisu maski opisane dla 0.7.0 powyżej.
Próba użytkownika z 8 listopada 23:45:19 zawierała jedynie 15 dodatnich pikseli,
2 odtworzone zakresy, 19 pominięć po CPU seal i 7 pominięć shaderów alpha/depth.
Przedwczesne odcinanie drawów według czasu CPU było błędem kolektora.

### Kolejność wykonania

`graph_probe.cpp` korzysta z istniejącego, zweryfikowanego widoku grafu silnika.
Na wejściu do wykonywania docelowej klatki sprawdza jej krawędzie **typu 1**:
łańcuch submission list. Typ 0 to zależności zadań CPU; nie jest używany jako
porządek GPU, a sumowanie obu typów nie tworzy poprawnego DAG.

Wymagane są unikalne node CVDC_BeginNpcMask oraz CVDC_PostUpscalingCapture,
w różnych grupach tego samego łańcucha. Przyjmowane są wyłącznie konkretne,
niepowtarzające się obiekty RenderElements w grupach pomiędzy nimi, view 0.
Nie zgadujemy kolejności z indeksów w tablicy ani nazw samych klas. Brak ścieżki,
rozgałęzienie/nieprawidłowe uchwyty/cykl badanego łańcucha odrzuca przechwycenie.
Forward_NoTXAA, znajdujące się po punkcie capture, nie jest częścią maski.

`instance_mask.cpp` tworzy zasoby podczas arm, przed rozpoczęciem przyszłego
pełnego grafu. Jeśli alokacja przekroczy granicę klatki, zwraca przez snapshot
nowy docelowy frame; kolektor przyjmuje go jako dolną granicę capture/owners.
Clear jest nagrywany po StartRender, a odczyt maski razem z RGB/upscaled depth
po ApplyTXAA w TXAA_Blurs. Graf ustala kolejność wykonania tych list na GPU.
Draw przed copy w łańcuchu jest dozwolony także wtedy, gdy CPU nagrał go po
callbacku copy. Nie ma już odrzucania `draw_recorded_after_mask_seal`.

Snapshot wykonuje bariery RT/DS -> COPY_SOURCE, dwie kopie i przywrócenie stanów.
Każdy etap maski wymaga listy DIRECT. Po zakończeniu fence N+1 i sześciu markerów
kolektor sprawdza frame, podpis grafu, clear/copy i dopiero wtedy pobiera metadane,
porównuje głębię i publikuje katalog. Niezgodność odrzuca całość.

Hook ExecuteParallel jest wspólny dla diagnostyki grafu i walidacji maski;
`prof.cpp` nie zakłada drugiego hooka na ten sam adres. Nie wymaga to włączenia
dumpów/censusu ani REDGraph.ini. Włączenie samej maski nie generuje dumpów.

Pliki objęte integracją: istniejące instance_mask.cpp/.hpp, graph_probe.cpp,
prof.cpp, host.cpp, rg_host.h oraz kolektor frame_readback, render_collector,
capture i plugin. Nie dodano kolejnego modułu/projektu, bibliotek ani test suite.
Host 0.6.0+cvdc.4 ma **mask API 2** (rozszerzony rg_mask_info); stare pola
rg_host i upstream API v1 zachowują swoje offsety. Kolektor i host nadal muszą
pochodzić z jednej paczki; baza upstream oraz SDK pozostają przypięte bez zmian.

### Dwie maski i kontrola głębi

Bieżący wynik zapisuje:

```
pre_dlss/rgb.dds
pre_dlss/depth.dds
pre_dlss/npc_mask.dds
post_dlss/rgb.dds
post_dlss/depth.dds
post_dlss/npc_mask.dds
capture.json
```

Obie maski to R32_UINT (0=tło, 1=wybrany NPC). Nie powstaje już maska w korzeniu
nowego przechwycenia. Starsze dane użytkownika pozostają nietknięte; cleanup
przerwanych zapisów rozpoznaje obie wersje układu. Maski wchodzą do atomowego
zapisu i obliczenia wymaganego miejsca razem z resztą danych.

Natywna maska porównuje rzeczywistą głębię odtworzonej geometrii z zapisaną
natywną głębią sceny. Maska wyjściowa pobiera etykietę punktowo:
`src = floor(integer_output_pixel * native_size/output_size)` z clamp do obrazu.
Dodatnią etykietę zachowuje wyłącznie przy zgodności głębi natywnej próbki
z przechwyconą głębią wyjściową. Dla obu porównań obowiązuje początkowa tolerancja
`max(4*ULP(reference_depth),1e-8)`, skończone dodatnie depth <=1. Etykiety nigdy
nie są interpolowane; nie wypełniamy niezgodnych/niepewnych krawędzi.

To odwzorowanie sprawdzono na plikach użytkownika z 23:45:19: 100% dodatnich,
skończonych pikseli post depth zgadzało się z mapowaniem punktowym w tej tolerancji.
Mapowanie według środków pikseli dawało ok. 57%. Przeanalizowano offline shader
InitUpscaledDepth PS e26a1b0e887a05b9d4e4ca2d831bf2f6: gałąź point-load stosuje
właśnie całkowity piksel wyjściowy i floor po skalowaniu. Shader ma też wariant
filtrowany; nie zakładamy jego zgodności, dodatnie piksele z niezgodną głębią
są odrzucane, a liczby porównań i zgodności trafiają do JSON/logu.

Nie jest to dokładna segmentacja temporalnej rekonstrukcji DLSS. Nie odtwarzamy
jej historii ani nie obiecujemy identycznego pokrycia na krawędziach.
`exact_dlss_segmentation=false`, `coverage_complete=false` i
`ground_truth_validated=false` pozostają jawne. Zakres materiałów opaque,
pominięcia alpha/dissolve, brak pełnego morph/crowd i jedna osoba pozostają bez zmian.

JSON schema 9: npc_mask.path wskazuje post_dlss/npc_mask.dds; native_mask opisuje
oryginał, post_dlss_mask podaje mapowanie i depth_compared/matched_pixels.
Synchronizacja zawiera graph_signature, graph_validated, allowed_nodes,
clear_recorded i copy_recorded. Pominięcia mają osobną przyczynę
`pass_outside_gpu_snapshot_interval`, zamiast mieszać je z czasem CPU seal.

### Próba użytkownika

Zainstalować całą paczkę 0.8.0 z oboma DLL, przy wyłączonej grze. Po F8 sprawdzić
maskę w każdym podkatalogu razem z odpowiadającym mu RGB. Kanał R, integer, zakres
0–1. Wykonać widocznego NPC w środku kadru, częściowe zasłonięcie i ruch.
Pominięte włosy/alpha nie będą pełną sylwetką. W logu NPC mask oczekujemy
native_visible/post_visible i zgodności depth; przy braku plików — konkretnego
błędu capture, a nie niezauważonej podmiany klatki.

Weryfikacja obejmuje build i analizę zapisanych danych; nowy przebieg w grze
wymaga próby użytkownika. Nie przedstawiamy analizy starszego depth jako testu
nowego kodu replay na GPU.

Wydanie 0.8.0: kompilacje solucji Release i Debug zakończyły się powodzeniem.
Sprawdzono eksport build-info gotowego DLL (cvdc.4 / mask API 2, nieznane ABI
odrzucane) oraz CRC i zgodność wszystkich sześciu plików ZIP-a z Release.
Występują dwa wcześniejsze ostrzeżenia upstream o filesystem::u8path.
Usunięto stary ZIP 0.7.0; pliki audytu shadera nie pozostały w repozytorium.
Nie wykonano próby nowego buildu w grze.


## Oryginalne shadery i depth-only — 0.9.0 / cvdc.5

Zatwierdzony etap zastępuje stały PS oraz kolorowy bufor etykiet wcześniejszej
maski. Nadal dotyczy jednego wybranego NPC; nie wprowadza jeszcze reguły pokrycia
materiałów półprzezroczystych ani nowego mapowania właścicieli morph/crowd.

### Przebieg i bezpieczeństwo

Klon PSO zachowuje bytecode oryginalnego VS i PS, root signature, parametry,
tekstury i wejścia geometrii. NumRenderTargets=0; jedynym wyjściem jest własny
D32_FLOAT DSV. Oryginalny discard odrzuca fragment, a SV_Depth zachowuje obliczoną
przez materiał głębię. Bez PS nadal działa geometryczny depth-only. Własny DSV
ma reversed-Z clear 0 i zapis najbliższej głębi; kontrolę zasłonięcia względem
sceny wykonujemy po odczycie. Przywracamy PSO i wszystkie oryginalne OM targets
po draw. Nie dotykamy deskryptorów tekstur, root arguments ani buforów gry.

Audyt objął hashe wcześniejszego censusu i pominięć z trzech najnowszych capture.
Dopuszczono 87 PS: 52 zawierające discard i 8 z wyjściem shader depth (kategorie
mogą się pokrywać), oraz 76 VS bez zapisów do zasobów. Pięć PS z zapisami do UAV
pozostaje niedopuszczonych. Sprawdzono również shader flags; dopuszczone PS nie
wymuszają ForceEarlyDepthStencil. Listy są zamknięte; nieznane shadery nie są
uznawane automatycznie za bezpieczne. Brak celów koloru nie blokuje zapisów UAV.
Nie usuwamy instrukcji z oryginalnych shaderów i nie zgadujemy wartości tekstur.

Dwa obserwowane shadery włosów renderstage_hair_alpha_accum wykonują atomowe
zapisy do u1 i korzystają z ich wyników. Ich ponowne wykonanie mogłoby zmienić
bufory gry, dlatego pozostają pominięte. Późniejsze, zweryfikowane shadery
hair_gbuffer_velbuff_solid mogą być odtwarzane z oryginalnymi wejściami. Nie jest
to obietnica pełnego pokrycia półprzezroczystych końcówek włosów. Shadery
hair_basecolor_blend przechodzą dodatkowo bramkę blendingu, która nadal odrzuca
materiały półprzezroczyste. Pozostałe bramki geometrii, stencil, rasteryzacji,
viewportu, ownerów, aktywnych query i porządku submission pozostają.

Kopie VS/PS są współdzielone między deskryptorami PSO. Klucz uwzględnia HASH,
checksum kontenera i rozmiar; łącznie z deskryptorami obowiązuje dotychczasowy
limit 64 MiB. Zapobiega to powielaniu dużego PS dla każdej permutacji stanu.
Nie pakujemy bytecode gry ani kompilatora uruchamianego w grze.

### Odczyt i metadane

Odczyt GPU obejmuje teraz pięć obrazów: dwie pary RGB/depth oraz własny depth NPC.
Wszystkie pięć markerów i fence N+1 są obowiązkowe. Odczyt NPC depth nadal jest
po upscalingu, w tej samej klatce i na liście pary post_dlss. Przechodzimy tylko
DS -> COPY_SOURCE -> DS. Usunięto własny R32_UINT render target, RTV heap,
jego clear, readback i bariery, stały PS oraz generowanie go przez CMake.
DXC pozostaje potrzebny przy budowaniu istniejącej nakładki diagnostycznej.

Na workerze dodatnie, skończone wartości własnego depth w (0,1] tworzą kandydatów.
Po zgodności z native scene depth otrzymują etykietę 1; reszta ma 0. Dalsze
odwzorowanie po DLSS zachowuje istniejące punktowe mapowanie i kontrolę depth.
Ścieżki obu masek pozostają pre_dlss/npc_mask.dds i post_dlss/npc_mask.dds, R32_UINT.
Wycinanie maski w CPU i zapis są objęte dotychczasowym atomowym przechwyceniem.

JSON schema 10 zapisuje method=original_vs_ps_depth_only, original_ps_unmodified,
color_targets_bound=0 oraz liczniki original_ps_ranges, no_ps_ranges,
discard_ranges i shader_depth_ranges. Ostatnie dwa oznaczają zakresy drawów
z odpowiednimi cechami shadera, nie liczbę faktycznie odrzuconych pikseli.
Przyczyny pominięć odróżniają nieznany shader, zapisy UAV, wczesną głębię,
blending i pozostałe ograniczenia stanu. Dla masek nadal coverage_complete=false,
ground_truth_validated=false i exact_dlss_segmentation=false.

Mask API 3 zmienia rg_mask_info: usuwa labels, dodaje liczniki przebiegów.
Tabela rg_host zachowuje dotychczasowe offsety i sygnatury funkcji; rozmiar
mask_info i build-info zabezpieczają przed mieszaniem różnych wydań.
Baza upstream i RED4ext SDK bez zmian; jedna paczka 0.9.0 z oboma DLL.

### Weryfikacja i próba w grze

Przeprowadzono jednorazowy offscreen przebieg D3D12 na WARP. PS wypisywał kolor
oraz SV_Depth=0.25, geometria miała depth=0.75, a lewa połowa 4x4 była odrzucana
przez discard. Bez jakiegokolwiek RTV pipeline został utworzony i wykonany:
8 pikseli pozostało clear=0, 8 miało dokładnie shader depth=0.25 po readbacku.
To potwierdza mechanizm depth-only/PS/wycinania, nie działanie shadera gry na NVIDIA.
Nie dodano utrzymywanego test suite; pliki jednorazowej próby są usuwane po pracy.

W grze należy zainstalować pełny ZIP, ustawić NPC z widocznymi włosami i ubraniem,
wykonać F8 oraz częściowe zasłonięcie i ruch. Porównać obie maski z odpowiadającym
RGB; w JSON oczekujemy dodatnich discard_ranges i, przy włosach, shader_depth_ranges.
Pozostają możliwe jawne pominięcia blendingu/UAV/nieznanych shaderów i geometrii.
Nie przeprowadzono jeszcze tej próby w grze.

Wydanie 0.9.0: solucja Release i Debug skompilowana poprawnie; wykonano powyższą
próbę WARP oraz sprawdzono build-info cvdc.5 / mask API 3 (inne ABI odrzucane).
CRC ZIP-a i zgodność sześciu plików z Release są prawidłowe. Pozostały dwa
wcześniejsze ostrzeżenia upstream filesystem::u8path. Usunięto stary ZIP 0.8.0,
stare instance_mask.hlsl/instance_mask_shader.hpp oraz katalog jednorazowej próby.
Nie dodano testów do repozytorium i nie wykonano próby nowego moda w grze.


## Maski wszystkich kandydatów — 0.10.0 / cvdc.6

Zastępuje wybór jednego NPC z poprzednich wydań. SelectMaskCandidates w
kolektorze zatrzymuje wszystkich potencjalnie znajdujących się w kadrze oraz
niepewnych (brak kamery/mesha/bounds). Odrzuca tylko przypadki z kompletem
sprawdzonych reference bounds poza kadrem. Wybór używa obserwacji przy arm,
nie stanowi jeszcze dokładnej animowanej geometrii zsynchronizowanej z obrazem.
Sesyjne ID są sortowane i otrzymują etykiety 1..N. Strong handles oraz mapa
właścicieli pozostają przypięte do jednego przechwycenia.

### Warstwy i łączenie na GPU

instance_mask.cpp tworzy R32_TYPELESS Texture2DArray, osobny D32_FLOAT DSV
na osobę. Oryginalne draw ranges trafiają do warstwy właściciela. Niepewni
właściciele/niepoprawne zakresy są pomijani; nieznani właściciele innych zakresów
tego samego batcha nie unieważniają prawidłowo zidentyfikowanego zakresu NPC.
Root arguments, oryginalne VS/PS, discard i SV_Depth pozostają zachowane.

Po upscalingu shader compute porównuje każdą warstwę z natywną głębią sceny.
Dokładnie jeden zgodny właściciel daje label=warstwa+1, brak zgodnego daje 0.
Kilku zgodnych w tolerancji daje UINT_MAX, który worker zamienia na 0 i zlicza
jako niejednoznaczność. Nie wybieramy arbitralnie jednego z nakładających się ID.
Tolerancja pozostaje max(4 ULP(scene),1e-8), skończone depth w (0,1].

Natywny depth jest kopiowany do prywatnego zasobu GPU przy odczycie pary pre,
z tego samego źródła w COPY_SOURCE. Kopia przechodzi do NON_PIXEL_SHADER_RESOURCE
i jest referencją resolve po DLSS. Późniejsza zmiana lub aliasowanie źródła nie
wpływa na porównanie. Nie rozszerzamy życia oryginalnego depth do post. GPU resolve
ma własny root signature, compute PSO i shader-visible heap. Callback zwraca
RG_PASS_TOUCHED_STATE, więc host przywraca stan gry; dotyczy także błędów.
Warstwy wracają do DEPTH_WRITE przed zakończeniem resolve, a wynikowa maska
przechodzi UAV -> COPY_SOURCE. Pozostaje pięć readbacków: cztery obrazy oraz
jedna scalona maska. Pełnych warstw per NPC nie kopiujemy na CPU.

Utrzymano certyfikat submission typu 1, clear przed rysowaniami i resolve/copy
po nich, te same frame/view oraz pięć markerów i fence N+1. Późniejsza kolejność
CPU nadal nie odrzuca drawów należących do wcześniejszych list GPU.
Shader-visible heap i zasoby są zwalniane przez retire, również po anulowaniu.

Limit payloadu własnych tekstur wynosi teraz 256 MiB (warstwy + etykiety + kopia natywnej głębi), aby
obsłużyć wiele osób przy natywnej rozdzielczości aktualnego profilu. To budżet
PoC, nie maksymalna liczba NPC w grze. Dodatkowo obowiązuje limit liczby slice
D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION. Brak miejsca odrzuca całość z logiem
liczby celów/kodu błędu; nigdy nie obcina listy. Pozostają limity deskryptorów,
PSO i readbacku poprzednich etapów. Brak kandydatów daje maskę tła.

### Etykiety, widoczność i materiały

Obie maski nadal są R32_UINT: pre_dlss/npc_mask.dds i post_dlss/npc_mask.dds.
Odwzorowanie po DLSS przenosi dowolną etykietę 1..N, zamiast tylko wartości 1,
z dotychczasową kontrolą głębi. Tabela npc_mask.targets zawiera label, npc_id,
native_pixels, post_pixels i visible. visible_npc_ids wyznaczamy z co najmniej
jednego jednoznacznego piksela końcowej maski po DLSS.
Częściowo zasłonięty NPC zostaje ze swoją widoczną częścią. Osoba bez pikseli
nie trafia na listę widocznych; status occluded_or_unresolved odróżnia to od
udowodnionego pełnego zasłonięcia przy nadal niepełnym pokryciu materiałów.

W JSON 11 usunięto pojedyncze npc_id/npc_label i wybór według środka kadru.
Dodano targets, visible_npc_ids, layer_bytes i ambiguous_native_pixels.
Statystyka native candidate_pixels oznacza piksele pasujące do co najmniej
jednej warstwy (w tym niejednoznaczne). Nie mierzymy liczby odrzuconych
fragmentów wszystkich warstw; native depth_disagreement_pixels ma null.

Każde pominięcie ma npc_label oraz pso_state: depth enable/function, stencil
front/back function, sample count/mask, alpha-to-coverage, fill mode, forced
samples, conservative raster, depth/slope bias, blending i logic op.
To pozwoli ustalić konkretną bramkę blokującą hair_gbuffer. Nie wyłączono jej
na ślepo i nie deklarujemy jeszcze naprawionego pokrycia włosów. UAV/blending,
niezweryfikowane shadery i pozostałe ograniczenia nadal pozostają jawne.

Zmiany mieszczą się w uzgodnionych istniejących modułach kolektora oraz hosta.
CS jest wbudowany w instance_mask.cpp, kompilowany przez wspólny CMake do
nagłówka w build/. Bez runtime kompilatora i nowych projektów. Host cvdc.6
używa mask API 4 (tablica celów, prywatna kopia scene depth i GPU resolve); kolektor wymaga
całej paczki. Baza upstream i SDK bez zmian.

### Weryfikacja

Jednorazowa próba D3D12/WARP uruchomiła rzeczywisty CS wygenerowany przez build.
Na trzech syntetycznych warstwach i scenie 4x2 oczekiwano etykiet
[1,1,2,0;1,2,0,UINT_MAX]. Readback był dokładnie zgodny: dwie widoczne osoby,
trzecia całkowicie zasłonięta, tło i konflikt równej głębi. Nie jest to test
integracji z grą ani potwierdzenie stanu materiałów na NVIDIA. Tymczasowy helper
nie stanowi utrzymywanego test suite i jest usuwany przed zakończeniem etapu.

Próba użytkownika: zainstalować pełny ZIP 0.10.0 i wykonać F8 przy kilku NPC,
przy wzajemnym i częściowym zasłonięciu oraz przy ścianie. Sprawdzić obie maski,
tabelę labels/ID, visible_npc_ids i stany PSO włosów. Podgląd integer R powinien
obejmować zakres 0..największa etykieta (autofit), nie ograniczenie 0..1.
coverage_complete i ground_truth_validated nadal false.

Weryfikacja wydania 0.10.0: solucja Release i Debug skompilowana; build-info
cvdc.6 / mask API 4, obce ABI odrzucone. ZIP ma sześć zgodnych plików i prawidłowe
CRC. Próba WARP objęła także prywatną kopię R32G8X24 native depth i odczyt
SRV R32_FLOAT_X8X24. Sprawdzono rzeczywistą funkcję MaskJson na fiksturze:
poprawny JSON, visible_npc_ids wynikające z liczby pikseli i dokładne wartości
PSO pominięć. Katalog obu jednorazowych prób i stary ZIP 0.9.0 usunięto.
Pozostają dwa wcześniejsze ostrzeżenia upstream o filesystem::u8path.
Nie przeprowadzono próby nowego przebiegu w grze ani naprawy konkretnego stanu
PSO włosów — kolejne przechwycenie dostarczy potrzebnych szczegółów.


## Włosy ze stencil — 0.11.0 / cvdc.7

Ten etap rozszerza maski wszystkich NPC z 0.10.0. Nie zmienia synchronizacji,
zasad widoczności, par RGB/depth ani odwzorowania maski po DLSS. API masek 5,
JSON 12; kolektor wymaga dokładnie hosta cvdc.7 z paczki.

Analiza trzech przechwyceń z 2026-11-09 09:34 potwierdziła 3, 5 i 2 widoczne
ID oraz zgodność liczników z DDS. Nieblendowane shadery hair_gbuffer_velbuff_solid
były odrzucane przez StencilEnable=1 i front/back EQUAL (3), pomimo prawidłowych
pozostałych stanów. Część drawów była odrzucana wcześniej przez listę VS.

W instance_mask.cpp dodano dwa VS po audycie lokalnego shader_final.cache:
08c74c6dfac58beee1303bc21246ea4b i 42fc0fe886055225c25bcdaf0f0e3a30.
Są to skinned VS 6.0 z odczytami SRV/CBV i wyjściami etapu, bez UAV, atomików
i zapisów do zasobów. Oryginalny bytecode jest nadal pobierany z PSO gry, bez
jego modyfikacji i bez dystrybucji plików shaderów gry.

Wyjątek stencil dotyczy wyłącznie PS 476a23ff00ebac8fdb2db7ce1d155e6c oraz
585859169ff0ed523277312dce1decad (hair GBuffer solid). Wymaga EQUAL na obu
stronach oraz oryginalnego braku zmian stencil (write mask 0 lub wszystkie
operacje KEEP). Pozostałe ograniczenia shaderów i stanów nadal obowiązują.
Blendowane przebiegi hair_basecolor_blend i akumulacja z zapisami UAV pozostają
pomijane. To nie jest pełne pokrycie półprzezroczystych kosmyków.

Warstwy NPC mają teraz R32G8X24_TYPELESS z DSV D32_FLOAT_S8X24_UINT, SRV płaszczyzny
0 ma R32_FLOAT_X8X24_TYPELESS. Przed każdym dopuszczonym draw włosów kopiujemy
wyłącznie stencil z aktualnego oryginalnego DSV do właściwej warstwy NPC.
Dotychczasowa prywatna głębia ciała zostaje zachowana. PSO maski zachowuje
oryginalny stencil read mask, funkcje EQUAL i bieżący OMSetStencilRef; blokuje
zapis stencil. Oryginalne VS/PS, discard i SV_Depth pozostają niezmienione.
Po replay przywracamy PSO i cele gry.

Uchwyty DSV są mapowane przez obserwację CreateDepthStencilView oraz obu metod
CopyDescriptors urządzenia. Mapa ma limit 65536 wpisów; nie przechowuje referencji
utrzymujących tekstury gry przy życiu. Używamy wyłącznie zasobu aktualnie
prawidłowo związanego przez grę. Akceptowany jest jawny DSV 2D mip 0, D32S8,
jedna warstwa/mip/próbka, rozmiar natywny (również widok 2DArray o jednej
warstwie 0 na takim zasobie). Nieznany/defaultowy deskryptor jest
pomijany z original_stencil_descriptor_or_format_not_tracked.

Stany źródła są śledzone przez ResourceBarrier tylko w obrębie tej samej listy
poleceń od Reset/ClearState, bez wnioskowania z kolejności innych workerów.
Śledzenie działa tylko podczas przechwycenia. Każde uzbrojenie ma osobny numer
epoki; wiedza sprzed przerwy w śledzeniu nie może zostać ponownie użyta.
Split begin i aliasing unieważniają wiedzę. Stan stencil musi być znanym stanem
DEPTH_READ lub DEPTH_WRITE, ewentualnie z dodatkowymi flagami SRV. Brak takiego
stanu to original_stencil_state_not_known_on_recording_list. Nie zgadujemy
DEPTH_READ na podstawie samej flagi read-only DSV. Kopia chwilowo odpina OM,
przełącza wyłącznie płaszczyznę stencil źródła do COPY_SOURCE i prywatną do
COPY_DEST, a następnie przywraca dokładne poprzednie stany. Nie zmienia trackera
gry, shader-visible heaps, root args ani StencilRef. Hooki są odpinane przy unload.

D32S8 zajmuje 8 zamiast 4 bajtów na piksel warstwy. Limit payloadu własnych
tekstur wzrósł z 256 do 512 MiB, aby zachować obsługę próby z 40 kandydatami przy
1485x835. Nadal przekroczenie limitu odrzuca całe przechwycenie. Jest to limit
payloadu, nie pomiar całkowitej alokacji sterownika.

capture.json zawiera stencil_copied_ranges i hair_stencil_policy; log NPC masks
zawiera stencil_copied. Dodatnia wartość potwierdza nagranie kopii i replay
obsługiwanego przebiegu, a nie liczbę widocznych pikseli włosów. Widoczność nadal
wynika z końcowej maski po porównaniu głębi. Pokrycie pozostaje częściowe.

Do próby w grze: zainstalować całą paczkę 0.11.0, zrobić F8 na kilku osobach
z włosami i porównać obie maski z RGB. Sprawdzić stencil_copied_ranges oraz nowe
przyczyny pominięć. Zachowanie deskryptorów i barier silnika wymaga tej próby;
sama kompilacja nie potwierdza kompletności włosów.


Weryfikacja 0.11.0: oba projekty Release i Debug zbudowane przez solucję VS.
Próba GPU na WARP kompilowała rzeczywistą funkcję copyStencil i obserwator barier
z instance_mask.cpp do jednorazowego programu w build/. Stencil [0,3,3,5]
skopiowany do drugiej warstwy NPC przepuścił przy EQUAL(ref=3) tylko piksele 1 i 2:
głębia [0.5,0.75,0.75,0.5]. Głębia pierwszej warstwy [0.125,...] i źródła
[0.25,...] pozostała bez zmian. Sprawdzono odrzucenie nieznanego stanu i
przywrócenie źródłowego DEPTH_READ|PIXEL_SHADER_RESOURCE|NON_PIXEL_SHADER_RESOURCE.
Warstwa debug D3D12 nie zgłosiła błędów; jedyne ostrzeżenia próby dotyczyły
celowo innych niż optimized clear value wartości użytych do kontroli głębi.
Program i artefakty tej próby usunięto, bez dodania zestawu testów do repozytorium.
Sprawdzono tożsamość DLL cvdc.7/API 5, odrzucenie obcego ABI i zgodność sześciu
plików ZIP z Release. Nie wykonano jeszcze próby tej wersji w grze.


## Naprawa startu gry — 0.11.1 / cvdc.8

Wersja 0.11.0 jest wadliwa: w deviceHooks pominięto CreateSampler (slot 22)
pomiędzy CreateDepthStencilView (21) a CopyDescriptors (23). Hook CopyDescriptors
trafił do slotu CreateSampler, a CopyDescriptorsSimple do CopyDescriptors.
Wywołania tworzenia samplerów przekazywały argumenty z niewłaściwą sygnaturą
funkcji. Logi prób użytkownika 2026-11-09 10:32 i 10:33 pokazują access violation
przy starcie w nvwgf2umx.dll, przed uzbrojeniem F8. Zainstalowany DLL ma hash
zgodny z wydanym 0.11.0; przyczyna leży w naszym podłączeniu hooków.

Poprawiono wyłącznie indeksy instalacji i odpinania hooków w instance_mask.cpp:
DSV 21, kopiowanie zakresów 23, kopiowanie proste 24. CreateSampler 22 pozostaje
niezmieniony. Nazwane stałe opisują także zakres VirtualProtect obejmujący teraz
cztery sloty 21..24, z pominięciem samplera przy podmianie. Logika masek włosów,
stencil, shaderów, pamięci i synchronizacji pozostaje taka jak w 0.11.0.
Host cvdc.8 zachowuje mask API 5 i JSON 12. Instalujemy kolektor 0.11.1 oraz
REDGraph cvdc.8 z jednego ZIP-a; kolektor odrzuca poprzedni host.

Sprawdzono pozycje wszystkich hooków urządzenia i listy poleceń przez offsetof
struktur C-vtable z używanego Windows SDK 10.0.26100. Rzeczywisty kod deviceHooks,
callbacków i odpinania skompilowano do jednorazowej próby. Na WARP i lokalnym GPU
z włączoną warstwą debug D3D12 przeszły: zakładanie idempotentne, CreateSampler,
CreateDepthStencilView, obie metody CopyDescriptors dla DSV i samplerów oraz dwa
cykle odpinania/ponownego zakładania. Potwierdzono prawidłową mapę zasobów DSV,
niezmieniony slot samplera i przywrócenie wszystkich oryginalnych adresów metod.
Warstwa debug nie zgłosiła błędów. Ostrzeżenia próby dotyczyły ignorowanego pola
ComparisonFunc w samplerze nieporównującym. Poprzednia próba kopiowania stencil
z 0.11.0 nie obejmowała podłączania hooków i nie mogła wykryć tej regresji.

Nowa wersja wymaga potwierdzenia startu gry i następnie F8 w grze. Nie traktujemy
próby izolowanego urządzenia jako dowodu zgodności wszystkich modów użytkownika.

Release i Debug 0.11.1 zbudowane przez solucję VS. ZIP zawiera sześć plików
zgodnych z Release; eksport DLL potwierdza cvdc.8 / mask API 5 i odrzucenie
obcego ABI. Wadliwy ZIP 0.11.0 i jednorazowe programy weryfikacyjne usunięto
z katalogu build. Nie zmieniano instalacji gry ani danych użytkownika.


## Akceptacja etapu masek widocznych NPC — 2026-11-09

Użytkownik potwierdził poprawny start gry z paczką 0.11.1 oraz wizualnie poprawne
przechwytywanie włosów w nowych maskach. Na tej podstawie uzgodniono zakończenie
bieżącego etapu PoC. Nie wykonywano kolejnych zmian kodu ani buildu.

Sprawdzono pięć przechwyceń z sesji redgraph-2026-11-09-10-46-28.log oraz
cyberpunkvisiondatacollector-2026-11-09-10-46-28.log:

| Czas przechwycenia | Kandydaci | Widoczne ID | Przebiegi z kopią stencil |
| --- | ---: | ---: | ---: |
| 2026-11-09 10:49:22 | 5 | 2 | 9 |
| 2026-11-09 10:49:29 | 44 | 4 | 7 |
| 2026-11-09 10:49:42 | 15 | 6 | 10 |
| 2026-11-09 10:49:51 | 30 | 10 | 0 |
| 2026-11-09 10:50:01 | 36 | 10 | 8 |

Wszystkie mają complete=true, kolektor 0.11.1 i prawidłowego hosta cvdc.8/API 5.
W każdym certyfikat kolejności GPU jest poprawny, maska ma tę samą klatkę co
RGB/depth, nie ma niejednoznacznych pikseli właściciela ani odrzuceń maski przy
porównaniu głębi po DLSS. Bezpośrednio odczytane etykiety i liczby pikseli obu
plików DDS zgadzają się z tabelami JSON. Nie znaleziono wpisów error/warning/crash
w obu logach tej sesji. Ocena wizualna włosów pochodzi od użytkownika; ta analiza
nie stanowi osobnego, wyczerpującego audytu wizualnego wszystkich osób.

Zakres zaakceptowany: maski instancji wszystkich kandydatów z wyznaczaniem
widocznych ID z końcowych pikseli, obsługa zweryfikowanego nieblendowanego przebiegu
włosów ze stencil, wersja natywna i odwzorowanie po DLSS z kontrolą głębi.
Pozostają jawne ograniczenia: blending, niezweryfikowane shadery i niepowiązana
geometria, w tym część morph/crowd. Brak pikseli nadal nie jest dowodem pełnego
zasłonięcia, a odwzorowanie po DLSS nie jest dokładną segmentacją rekonstrukcji
temporalnej. coverage_complete=false i ground_truth_validated=false pozostają
prawidłowymi oznaczeniami. Rozszerzanie pokrycia lub walidacji wymaga osobnego
uzgodnienia; nie blokuje zamknięcia zaakceptowanego etapu PoC.


## Komponenty i statyczne rigi — kolektor 0.12.0

Host pozostaje cvdc.8 / mask API 5, bez zmian źródeł i DLL. Wspólna paczka 0.12.0
zawiera nowy kolektor i ten sam REDGraph. capture.json ma schemat 13: widoczne NPC
w npcs[] łączą npc_id/mask_label z komponentami i ich rig_id/rig_ref. Definicje są
w rigs/rig_<numer>.json w przechwyceniu. Odczyt wyłącznie statyczny, na wątku gry
przed uzbrojeniem maski, bez Load/Fetch i bez dynamicznych transformacji kości.
Nie zmienia to certyfikatu synchronizacji obrazów i maski. Wiązanie komponentu
z konkretnym draw nie jest jeszcze osobno zweryfikowane. Szczegóły i procedura
próby są w sekcji 35 specyfikacji wykonawczej.


## Odczyt rigów dopiero po masce — kolektor 0.12.1

Host i mask API bez zmian. Kolektor zleca odczyt rigów na wątku gry dopiero
po odczycie GPU i wyznaczeniu widocznych ID z post-mask (postPixels>0).
Nie odczytuje rigów dla pozostałych kandydatów. Zachowuje uchwyty i kontrolę
frame do końca przekazania danych. JSON 14 zawiera fazę odczytu, collection_status
i read_npc_count. Szczegóły w sekcji 36 specyfikacji. Limit 512 MiB warstw GPU
nie został zmieniony i nadal może odrzucić próbę przed odczytem rigów.


## Bufor roboczy i pula pokrytych pikseli — 0.13.0 / cvdc.9

Mask API 6 zastępuje tablicę pełnoobrazowych warstw jednym D32S8 scratch,
listami per pixel/NPC w puli 128 MiB i końcowym resolve. Oryginalne VS/PS,
zasoby shaderów, stencil włosów, najbliższa głębia dla każdego NPC i synchronizacja
pozostają zachowane. Status GPU (przepełnienie/błąd list) jest weryfikowany przez
kolektor przed publikacją całego przechwycenia. JSON 15 i log Sparse mask podają
pamięć, użyte wpisy oraz liczbę merge dispatchów. Szczegóły w sekcji 37 specyfikacji.
Wspólna paczka zawiera zgodny kolektor 0.13.0 i host cvdc.9; starszy host jest
odrzucany przez kontrolę tożsamości.


Pierwsza próba gry 0.13.0 z 2026-11-10 11:25:52: 43 kandydatów, 28 widocznych
NPC, 28976 wpisów sparse (flags=0), 31 wspólnych statycznych rigów i 94 odwołania
komponentów. DDS i powiązania zgodne z JSON; wszystkie pola definicji dostępne,
a rekonstrukcja referencyjnych transformacji local -> model zgodna numerycznie.
Szczegóły, granice walidacji i stan logów zapisano w sekcji 38 specyfikacji.

## Obserwacja root — 0.14.0 / cvdc.10

Wspólny engine_250.hpp uzupełniono o wyraźnie oznaczony kandydacki układ
animAnimNode_Output. Używa go wyłącznie obserwator kolektora, a nie maska hosta.
Rewizję dystrybucji zwiększono do cvdc.10; mask API pozostaje 6, API właścicieli 1
oraz publiczne ABI hosta pozostają zgodne. Nie zmieniono shaderów, sparse mask,
stencil włosów ani synchronizacji obrazów. Instalacja nadal obejmuje jeden ZIP.

Kolektor rozpoznaje metodę poprzez RTTI i sprawdza PE/prolog przed hookiem.
Czyta po oryginale, bez modyfikacji grafu i danych gry. Nie eksportujemy nowego
API animacji REDGraph. Próbki wiążemy po rzeczywistym komponencie i zasobie;
zużycie przez renderer pozostaje niezweryfikowane. Zakres, pliki, ograniczenia
i instrukcja próby znajdują się w sekcji 39 specyfikacji wykonawczej.

## Pełny stos pozy i metadane — 0.15.0 / cvdc.11

engine_250.hpp zawiera rozpoznane statycznie pola liczników stosu i metadanych
kontekstu animacji. Używa ich wyłącznie pasywny kolektor przy istniejącym hooku
Output Sample; nie dodano hooków węzłów rozszerzających stos. Rewizja pakietu
rośnie do cvdc.11, mask API 6 i ABI publicznych funkcji pozostają bez zmian.
Shaders, stencil włosów, sparse mask oraz synchronizacja GPU nie są zmienione.

Statyczna identyfikacja w PE 2.5: nazwa animAnimNode_StackTransformsExtender
RVA 0x3276ae0 → rejestracja 0x1614407 → vtable klasy RTTI 0x35a2c80 →
ConstructCls 0xd5e3c4 → vtable instancji 0x30fac58 → Sample 0x3b04b4.
Sample wywołuje 0x328bc8: odczytuje stary total (+0x24), zwiększa liczbę
rozszerzeń (+0x1c), liczy nowy total jako [+0]+[+8]+[+0x1c] i zapisuje QsTransforms
pod indeksem stary_total+i, z krokiem 0x30. Nazwy trafiają do metadanych.
0x328dc4 zapisuje nazwy/rodziców i referencje, a resolver 0x3b0860 odczytuje
nazwy z metadata+0x30 dla sumy metadata[+8]+[+0x10]+[+0x20].
To potwierdza mechanizm rozszerzeń w pliku gry, ale nie identyfikuje dwóch
konkretnych wpisów NPC 380. Ich treść i stabilność układu wymagają runtime.

Zakres zapisu, mapowania i próby opisuje sekcja 40 specyfikacji. Jedna paczka
nadal instaluje oba zgodne DLL; konfiguracja użytkownika nie jest dołączana.

## Częściowe szkielety — kolektor 0.16.0

Mapowanie częściowych szkieletów zmienia wyłącznie kolektor i JSON18.
Host pozostaje cvdc.11, mask API 6, bez zmian API, hooków, shaderów i masek.
Jedna paczka zawiera nowe DLL kolektora oraz ten sam przypięty host.
Brakujące kości mają null/status; nie uzupełniamy ich danymi referencyjnymi.
Zakres i próba: sekcja 43 specyfikacji wykonawczej.

## Obserwacja skinningu — 0.17.0 / cvdc.12

Dodano skinning API 1 na końcu tabeli rg_host: skinning_watch i
skinning_snapshot. Istniejące pola i struktury owner/mask zachowują układ,
API właścicieli instancji pozostaje 1, mask API 6. Identyfikacja buildu ABI 2
dodaje skinning_api_version; kolektor wymaga dokładnie zgodnego hosta.
Źródła i SDK pozostają przypięte do tej samej bazy.

engine_250.hpp opisuje kandydatów UpdateSkinning 0x2983c8 i Map 0x298860,
call site 0x325706 oraz vtable 0x305ca08. instance_owners.cpp obserwuje te
funkcje tylko dla wskazanych, przypiętych NPC. Zachowuje wynikową paletę CPU
i nazwane wejścia modelowe; mapowanie do CMesh wymaga tej samej tablicy
inverse-bind. Snapshot przy append jest własną kopią przenoszoną przez batch
do draw. Query jest legalne tylko w callbacku właścicieli, a klient kopiuje
wynik przed jego końcem. Pamięć jest ograniczona do 64 MiB i przy przepełnieniu
przechwycenie jest odrzucane. Zatrzymanie obserwacji poprzedza zwolnienie
uchwytów NPC na wątku gry. Nie zmieniono shaderów, masek, replay ani grafu GPU.

Nakładka porównuje pozycje z RGB i maską po DLSS. Stos grafu i pomarańczowy
fallback pozostają bazą porównawczą do walidacji nowego odczytu, jawnie
odróżnioną od cyjanowego szkieletu skinnera. Konflikt pozycji jest brakiem,
nie powodem wyboru jednej próbki lub uśrednienia. Biały kontur to maska po DLSS.

Nie zaimplementowano jeszcze dowodu konkretnej wersji palety zużytej przez
GPU: wspólny obiekt i snapshot CPU przy append tego nie zapewniają.
gpu_palette_consumption_verified i root_skin_source_verified pozostają false.
Układ i nowe hooki wymagają próby w grze; kompilacja jej nie zastępuje.
Szczegóły danych i próby: sekcja 47 specyfikacji. Wydanie to jedna paczka
CyberpunkVisionDataCollector-0.17.0.zip z oboma DLL, bez INI/logów/PDB.

## Pochodzenie bindingu — 0.18.0 / cvdc.13

Skinning API 2 rozszerza próbkę o binding_reason, binding_checks oraz liczniki
źródłowych i skopiowanych macierzy. Zachowano prefix tabeli hosta, owner API 1,
mask API 6 i build-info ABI 2. Kolektor wymaga zgodnego hosta z jednej paczki.
Nie zmieniono shaderów, masek ani kolejności submission.

instance_owners.cpp zastępuje błędny test adresów tablic sprawdzeniem zwykłej
ścieżki SkinnedMesh (+2a0=0x716888, +2c0=0x325ed4). Wymaga aktualnego bindingu
komponentu, zgodnej weak/strong referencji CMesh i kontrolera, par znaczników
binding+48/pose+30 i binding+50/holder+10. FNV-1a jest odtwarzany po pełnych
nazwach, inverse-bind, epsilonach i lodBoneMask, w kolejności silnika.
Każdy bajt macierzy runtime musi odpowiadać źródłowej tablicy CMesh, bez
założenia równości wskaźników. Powtórny snapshot sprawdza stabilność referencji,
znaczników, nagłówków i wszystkich czterech payloadów; także ponownie porównuje
kopię macierzy runtime. Kopie robocze uczestniczą w budżecie 64 MiB.

Obsługiwane są tablice do 2048 wpisów każda. To ochronna granica odczytu,
nie maksymalna liczba kości silnika. Przekroczenie daje jawny unsupported.
Inny konstruktor lub wariant override nie jest interpretowany jako zwykły CMesh.
Przyczyny obejmują unsupported_binding_creator_or_matrix_override, brak źródła,
niezgodną referencję zasobu, stale_binding_source_or_pose_token, nieobsługiwane
liczniki, fingerprint mismatch, matrix copy mismatch i zmianę źródła w trakcie.
Dalsze kontrole mapowania, pozy i palety pozostają aktywne. reason opisuje
pochodzenie bindingu, validation_stage wskazuje też ewentualny późniejszy błąd.
Przejście kontroli nie potwierdza wersji palety zużytej przez GPU.

Paczka: mod/build/windows-x64/bin/CyberpunkVisionDataCollector-0.18.0.zip.
Weryfikacja: kompilacja Release i Debug oraz kontrola zawartości ZIP.
Próba w grze pozostaje do wykonania: kilka kolejnych F8, NPC nieruchomi i w ruchu,
odczyt copied próbek oraz cyjanowych szkieletów na pose_check.dds po DLSS.

## Paleta GPU, ciało i głowa — 0.19.0 / cvdc.14

Skinning API 3: źródłowy komponent i przypięty rig w próbce, pełne źródłowe QS
każdej dostępnej kości oraz skinning_sources i skinning_gpu na końcu tabeli.
Owner API 1, mask API 6, build ABI 2 pozostają zgodne. JSON21. Jedna paczka oba DLL.
Nie dodano nowych plików źródłowych ani zależności. Mały CS jest osadzony w
instance_mask.cpp i kompilowany przez dotychczasowy Windows SDK DXC do build/.
Nie wymaga instalowania kompilatora shaderów w grze.

### Tożsamość źródła i obsługa morph

Statyczny łańcuch 2.5: ISkinableComponent dispatch 0x325580 iteruje bindingi
(+120/+12c); slot e0 bindingu 0x3255c4 przypina docelowy skin target (+40/+48)
i wywołuje 0x325648. Ten przekazuje niezmieniony descriptor do UpdateSkinning.
Hook source-dispatch ma kontrolę PE, prologu i callsite 0x4e4b4c. TLS jest
zagnieżdżalny. Identyfikacja nie opiera się na nazwie root/face_rig.
Na wątku gry przypinamy załadowane AnimatedComponent i ich zasoby rigów.
Observer sprawdza rzeczywisty source component, jego ID, path i pointer zasobu
zgodny z przypięciem; po skopiowaniu sprawdza je ponownie. Mapowanie weryfikuje
hash źródłowej kości ze spanem nazw descriptoru, nazwą siatki i indeksem palety.

Morph: zweryfikowane metody +2a0=0xee139c i +2c0=0xc0a030, vtable=0x30495b8.
Holder pochodzi z załadowanego MorphTargetMesh (+208), jego baseMesh token +68,
resource/control +28/+30. Nie wywołujemy Get/Fetch/Load na workerze. Override
macierzy +2f8/count+304 zastępuje bazową tablicę zarówno przy odtwarzaniu
fingerprintu, jak i porównaniu bindingu. Zachowano wszystkie pozostałe kontrole.
Bezpośredni renderProxy +1e8 dostaje właściciela dopiero po poprawnej obserwacji;
śledzony destructor bazy proxy kończy jego tożsamość. Inne warianty są pomijane.

### Dowód palety GPU

67 hashy VS z lokalnego shader_final.cache i zaobserwowanego census grafu
sprawdzono w DXIL: bieżąca INSTANCE_SKINNING_DATA.xy adresuje raw t10 jako
base + boneIndex*stride. Hashy nie zastępujemy podobnym shaderem; nie dystrybuujemy
bytecode gry. Osobny CS czyta t10 przez faktyczną GPU descriptor table drawu.
IASetVertexBuffers (slot 44 Windows SDK) śledzi wszystkie 32 sloty; reset,
ClearState i bundle unieważniają wiedzę. Layout musi mieć trzy float4
INSTANCE_TRANSFORM oraz uint4 INSTANCE_SKINNING_DATA pod offsetem48, stride64,
PER_INSTANCE, krok1. Pierwszy etap obsługuje zakres jednego wystąpienia na NPC.

Zasób IA jest rozpoznawany po żywym engine buffer i zakresie VA, z kontrolą
rozmiaru i przypięciem ID3D12Resource. UPLOAD/GPU_UPLOAD dopuszcza GENERIC_READ;
DEFAULT wymaga obserwowanego NPSR na tej liście. Nie zgadujemy ani nie zmieniamy
stanu buforów gry. CS czyta rzeczywisty offset, stride i transformację instancji,
sprawdza granice descriptoru, kopiuje całą paletę i zapisuje marker. Następnie
bariera własnego UAV→COPY_SOURCE i kopia do readback. Oryginalne shadery nie są
zmieniane. Przywracamy przez natywne RestoreState oba korzenie silnika, a potem
konkretne graphics root/heaps/tabele/PSO dla dalszych callbacków maski i klientów.

Kopia jest częścią zatwierdzonego node/łańcucha GPU tej samej klatki co RGB/depth.
Worker wymaga zakończenia fence frame+1 oraz markera w danym readback, porównuje
wszystkie słowa palety i transformację IA z kopią przy append. status1 to pełna
zgodność; 2 różnica palety, 3 oczekiwanie GPU, 4 nieobsługiwany shader/layout,
5 brak wiązań/grafu, 6 stan/zasób IA niepotwierdzony, 7 alokacja, 8 marker/zakres,
9 różna transformacja, 0 brak dowodu. Wynik dotyczy wyłącznie wskazanego drawu
oraz sekwencji, nie wszystkich materiałów NPC ani compute skinningu dla BLAS.
Dodatkowo PosePaletteMatches odtwarza każdą aktywną macierz z zapisanych QS
oraz wybranej inverse-bind: model * inverse-bind, CMesh kolumnowo, paleta
3x4 wierszowo. Wynika to z 0x298f4c → 0x299d80 → 0x298ee0. Błąd musi mieścić
się w 64*epsilon_float*(1+suma_abs_iloczynów). To konserwatywna osłona zaokrągleń
konstrukcji QS i dot4; odczyt GPU nadal porównujemy bitowo. status CPU5 oznacza
niezgodną pozę; zachowuje surowe dane, ale nie tworzy z nich szkieletu. Zgodna
paleta GPU przy niezgodnej pozie nie ustawia root_skin_source_verified.
Kopiujemy tylko pierwszy główny draw danego source sequence/proxy lifetime,
w docelowej klatce maski; wynik wskazuje dokładnie ten draw, nie wszystkie.
Nieobsługiwane próby bez buforów nie zajmują budżetu alokacji GPU.

GPU ma osobny limit64MiB uwzględniający wyrównanie committed allocations;
CPU zachowuje limit64MiB. Przepełnienie odrzuca capture. Zasoby przechodzą retire.

### Eksport i wspólna nakładka

Końcowe inventory łączy skin target z faktycznie zaobserwowanym źródłem oraz
ponownie potwierdzonym komponentem/zasobem animowanym. Ciało i głowa mają wspólne
npc_id, lecz odrębne source_component_id i rig_id. Overlay iteruje ich hierarchie,
bez łączenia rodziców przez podobne nazwy. Pełne dziedziny rigów są zapisane
w checks[].bones: dostępna pozycja lub null z unavailable_in_skinning_sample.
Każda próbka przechowuje też model_transform_qs i macierze CPU oraz wynik GPU.
Cyjan=GPU potwierdzone, niebieski=CPU bez dowodu GPU, pomarańczowy=fallback grafu.
Globalne flagi true wymagają potwierdzenia wszystkich eksportowanych próbek
i ich końcowych powiązań rigów. Nie deklarują pełnego pokrycia ani exact DLSS.

Weryfikacja przed wydaniem: Debug i Release, kompilacja CS z -WX, kontrola paczki.
Walidacja nowych hooków, morph i dowodu GPU wymaga próby w grze; nie była tu
wykonana. Paczka końcowa: CyberpunkVisionDataCollector-0.19.0.zip.

## Dopasowanie wersji CPU/GPU i eksport — 0.20.0 / cvdc.15

Próba 0.19.0 z 2026-11-11 obejmuje dziewięć przechwyceń (17:03:58–17:09:09),
401 próbek. Wszystkie przeszły kontrolę CPU (status 1, etap 9). Dla 355
odczytanych palet GPU transformacja instancji była identyczna, ale bajty palety
różne; 45 prób miało nieobsługiwany shader/układ, jedna nie miała dowodu GPU.
Nie było żadnego potwierdzenia GPU. Zgodność QS z własną paletą CPU nie dowodzi
zgodności z paletą konkretnego drawu. Starsze capture nie zawierają pełnego
odczytu GPU ani historii CPU, więc nie da się retrospektywnie potwierdzić
przesunięcia o określoną liczbę klatek.

W 0.19.0 SkinAtAppend brał najnowszy ukończony update komponentu. Nie było
powiązania tej wersji z wersją wybraną przez asynchroniczny upload/renderer.
0.20.0 usuwa to założenie, a nie kontrolę zgodności:

- `instance_owners.cpp` zachowuje niezmienny łańcuch ukończonych wersji w obecnym
  budżecie CPU 64 MiB. Append przypina jego ówczesną głowę. Aktualizacje po append
  nie mogą zostać wybrane wstecz. Zamknięcie okna kończy gromadzenie wersji.
- Po zatwierdzonym fence porównujemy pełne bajty faktycznego VS t10 z wersjami
  tego samego komponentu, epoch, źródła bindingu i przypiętego rigu. Przejściowy
  wskaźnik bufora pozy nie jest identyfikatorem assetu. Każdy kandydat zachowuje
  wcześniejsze kontrole tożsamości/pełnej kopii inverse-bind i QS × inverse-bind.
- Brak dokładnego dopasowania nadal daje `palette_bytes_differ`. Wiele równych
  palet dopuszczamy tylko dla identycznych nazwanych QS, indeksów i mapowania.
  Różne pozycje dają `ambiguous_exact_palette_versions` (10). Nie wybieramy
  najbliższego czasu ani najmniejszego błędu, nie zwiększamy tolerancji palet.
- Skinning API 4 dodaje `skinning_resolve` oraz pola dowodu dopasowania w
  `rg_skinning_gpu`. Funkcja zwraca wyłącznie wcześniej potwierdzoną kopię.
  Kolektor kopiuje całą wersję (QS, nazwy, mapowanie, sekwencję, QPC, źródło),
  zachowując dowód drawu i world z append. Błąd przekazania daje status 11,
  a nie fałszywe potwierdzenie. Overflow hosta/klienta odrzuca cały capture,
  także gdy nie dotarła żadna próbka. Nie skracamy historii po cichu.
- `render_collector.cpp/.hpp` przechowuje zarówno `append_sequence`, jak i
  `resolved_sequence`. JSON22 zachowuje liczbę kandydatów/dopasowań oraz
  `append_different_words` i `append_max_finite_absolute_error`. Zera w końcowym
  porównaniu oznaczają dokładnie dopasowaną wersję, nie ukrycie pierwotnego błędu.
- `capture.cpp` zapisuje `checks[].bones` po wyborze źródła skinningu. W 0.19.0
  kopiował grafowe pozycje/dostępność przed zastąpieniem ich skinningiem:
  głowa mogła mieć wszystkie null mimo narysowanego szkieletu. JSON i nakładka
  używają teraz tych samych pozycji. Dodano jawne `pose_palette_consistent`
  i `pose_palette_max_absolute_error`; fallback grafu ma osobny status kości.

Maski, shadery, włosy, odczyt obu par obrazów i synchronizacja grafu pozostają
w tym samym wariancie. Build ABI 2, owner API 1 i mask API 6 bez zmian;
upstream i SDK pozostają przypięte. Jedna paczka zawiera kolektor 0.20.0
oraz REDGraph 0.6.0+cvdc.15. Nie instalować jednego DLL osobno.

Próba końcowa: kilka F8 z bliską twarzą, całym ciałem, ruchem i odległymi NPC.
Sprawdzić `gpu_palette.status`, dowód wybranej sekwencji, kontrolę QS oraz
zgodność kości checks[] z pose_check.dds, RGB i maską po DLSS. Nieobsługiwane
shadery pozostają jawnie niepotwierdzone. Sam build nie potwierdza rozwiązania
runtime; wynik nowego dopasowania wymaga tej próby w grze.

Weryfikacja lokalna 2026-11-11: końcowy kod zbudowano w Debug i Release x64
przez istniejącą solucję Visual Studio/MSBuild. Release utworzył ZIP z sześcioma
plikami: oba DLL x64, trzy licencje i UPSTREAM.json. Sprawdzono CRC, zgodność
obu DLL z katalogiem Release i manifest hosta cvdc.15/API4. Pozostały tylko
wcześniejsze ostrzeżenia upstream C4996 u8path. Usunięto ZIP 0.19.0 i roboczy
staging CPack; zachowano dane użytkownika i standardowe cache builda.
Próby w grze 0.20.0 nie wykonano lokalnie. SHA256 paczki:
`4cc92fd6cce51d8b172b49c5085be4cc7301665d605b1e6fb1a3d7ad728bdae9`.

### Wynik próby w grze 0.20.0 — 2026-11-11

Przejrzano logi sesji 18:01:56 oraz pięć kompletnych przechwyceń JSON22:
18:04:15, 18:04:21, 18:04:25, 18:06:26 i 18:06:46. Host potwierdza
0.6.0+cvdc.15. Nie wykonano zmian implementacji ani nowego buildu w tej analizie.

- Łącznie 217 próbek CPU, wszystkie status 1 / etap 9, z poprawnym rzeczywistym
  źródłem, przypiętym rigiem i końcowym powiązaniem komponentu. Wszystkie mają
  pose_palette_consistent=true; największy błąd rekonstrukcji QS × inverse-bind
  wynosi 2.3384135494630698e-7.
- 199 odczytów GPU ma dokładnie zgodną pełną paletę i transformację instancji,
  zero różnych słów i zero błędu końcowego. Każdy ma jeden dokładny kandydat
  wśród trzech ukończonych wersji; wszystkie dopasowania wybierają wersję
  wcześniejszą niż append_sequence. Nie było palette_bytes_differ,
  niejednoznaczności ani błędu przekazania rozwiązanej kopii. Potwierdza to
  błąd poprzedniego założenia o najnowszej próbce CPU; odstępu w klatkach
  nie wyznaczamy z różnicy globalnych numerów sekwencji.
- Pozostałe 18 próbek ma status 4, unsupported_shader_or_instance_layout.
  Nie odczytano ich palety GPU. Dotyczą NPC 681 (15), 1247 (2), 888 (1),
  źródeł ciała i twarzy. W zapisanych metadanych ich VS hash jest zerowy:
  copy_palette kończy się przed skopiowaniem hasha. Dane nie rozstrzygają,
  czy chodzi o nieaudytowany VS, brak rozpoznanego PSO czy układ wejścia.
  Zarejestrowane drawy są indexed i mają pojedyncze zakresy instancji.
  Nie nazywamy tych prób różnicą palet. Globalne flagi potwierdzenia GPU
  pozostają prawidłowo false we wszystkich pięciu capture.
- Wszystkie JSON parsują się bez NaN/Infinity. 56 zestawów checks (38 ciała,
  13 twarzy, 3 collar, 2 hair_dangle) zachowuje właściwą definicję rigu,
  nazwy i rodziców. W pełnej domenie 7240 wpisów jest 5029 dostępnych pozycji;
  każda zgadza się z właściwą próbką skinningu tego NPC/source_component_id/rig_id.
  Liczniki dostępności i null/status są spójne. Błąd pustego eksportu głowy
  mimo narysowanej nakładki nie występuje.
- Przejrzano wizualnie wszystkie pięć par RGB/pose_check po DLSS, w tym ruch
  pieszych na dwóch ostatnich. Widoczne łańcuchy ciała i punkty twarzy pasują
  do postaci; brak widocznego systematycznego przesunięcia szkieletów.
  W 13 zestawach twarzy 3376 z 3466 projektowanych punktów trafia we własną
  etykietę, 90 w tło, żaden w etykietę innego NPC. To kontrola pomocnicza,
  nie dowód widoczności każdego stawu ani dokładności temporalnego DLSS.
  Liczby pikseli etykiet w plikach maski zgadzają się z JSON.
- W ostatnim capture NPC 888 ma 5 konfliktów nazwanych pozycji ciała;
  nakładka zachowuje 57 kości zamiast typowych 62. Surowe próbki tego źródła
  obejmują zarówno potwierdzone wcześniejsze wersje, jak i jedną niepotwierdzoną
  najnowszą próbkę status 4. Pięć odrzuceń jest zgodne z kontrolą rozbieżności
  współrzędnych w SkinPoints. Nie uśredniać ich ani nie usuwać kontroli.
- Log kolektora nie zawiera error/warning ani odrzuceń zapisu. REDGraph zgłasza
  znane ostrzeżenie publicznej subskrypcji mesh proxies (4096), bez dowodu,
  że spowodowało błąd analizowanych palet. Nie zmieniano tego limitu.

Wniosek: naprawę dopasowania wersji i eksportu JSON potwierdzono w runtime.
Pozostaje domknięcie dowodu GPU dla 18 nieobsługiwanych prób oraz wyboru
jednorodnego źródła pozy przy scalaniu szkieletu. Do tego czasu nie deklarować
pełnego potwierdzenia GPU wszystkich ciał i głów ani zakończenia całego etapu.

## Kolejne drawy i szkielet GPU — 0.21.0 / cvdc.16

Zaakceptowany zakres: ponawianie odczytu po odrzuconym drawie, dokładne przyczyny
odrzucenia, szkielet tylko z potwierdzonych danych GPU i jedna wspólna paczka.
Nie zmieniono whitelist shaderów, układu instancji ani tolerancji palet.

W analizie 0.20.0 wszystkie 18 nieobsługiwanych prób były pojedynczymi indexed
drawami w głównym węźle. Dla 17 z nich istnieją kolejne drawy tego samego
owner_generation, ale g_gpuSeen blokował ich odczyt już po pierwszym odrzuceniu.
VS hash zapisywano dopiero po udanym audycie i kontroli layoutu, co ukrywało
konkretną przyczynę. Nie wyciągamy z dostępności kolejnego drawu wniosku,
że na pewno ma on obsługiwany shader.

Zmiany w istniejących plikach:

- `instance_mask.cpp/.hpp`: osobne przyczyny dla braku PSO, nieaudytowanego VS,
  braku hasha, transformów/layoutu/semantyki/formatu/offsetu/streamu/step-rate,
  stride/range instancji, deskryptorów, grafu, stanu zasobu i alokacji/mapowania.
  Hash jest kopiowany przed odrzuceniem audytu. Gdy znany, zapisujemy slot/stride.
  Kod przyczyny ma nazwę z enum rg_skinning_copy_reason, bez zgadywania wariantów.
- `instance_owners.cpp`: grupa dowodu to frame/append_sequence/owner_generation.
  Odrzucenie admission nie zużywa grupy. Kolejny draw może nagrać kopię tylko
  przy tej samej zamrożonej wersji i world. Po nagraniu jednej kopii nie próbujemy
  kolejnych drawów, aby ukryć niezgodność palet po readback. Potwierdzenie nadal
  wymaga grafu, fence/markera, pełnych bajtów palety, world, pochodzenia bindingu
  oraz rekonstrukcji QS × inverse-bind. Historia CPU nie rośnie wstecz.
- Każda faktycznie podjęta próba zachowuje draw_id, copy status, reason, VS hash,
  slot i stride. Rejestr i jego capacity uczestniczą w CPU 64 MiB. GPU kopie
  mają dotychczasowy osobny budżet 64 MiB z wyrównaniem. Overflow/bad_alloc
  odrzuca capture. Window stop blokuje modyfikowanie rejestru przez spóźnione
  callbacki przed przekazaniem workerowi; zasoby GPU nadal podlegają retire.
- `rg_host.h`: skinning API 5 rozszerza rg_skinning_gpu o rejestr prób, reason
  i semantykę draw_id wskazującą rzeczywistą kopię. Lookup i skinning_resolve
  nadal używają oryginalnego drawu obserwacji. Nie oznaczamy odrzuconego drawu
  jako zweryfikowanego tylko dlatego, że udał się inny przebieg.
- `render_collector.cpp/.hpp`: własna kopia rejestru, osobne firstDraw/gpuDraw.
  Rozwiązana wersja i rejestr muszą zmieścić się także podczas tymczasowej kopii.
  Zaobserwowany konflikt world nie może zostać skasowany późniejszym resolve.
- `capture.cpp`: SkinPoints dopuszcza tylko status CPU 1, zgodność QS/palety,
  status GPU 1, tę samą klatkę/widok i końcowe powiązanie źródła/rigu. Wspólne
  nazwy wymagają identycznych pełnych QS, poza dotychczasową kontrolą world
  1 mm na współrzędną. Sprzeczna kość ma null oraz conflicting_gpu_confirmed_samples.
  Niepotwierdzone CPU/graf pozostają w JSON; usunięto ich ścieżkę rysowania
  i uzupełniania pozy. Cyjan to wyłącznie potwierdzona poza, biały kontur maski.
- JSON23: gpu_palette.attempts[], copy_reason, evidence_draw_id; checks podaje
  selected_gpu_samples/excluded_unverified_samples i pełną domenę źródłowego rigu.
  Globalne flagi nadal wymagają dowodu dla wszystkich eksportowanych próbek;
  samo pominięcie CPU przy składaniu nakładki ich nie zmienia na true.

Analiza danych 0.20.0 dla nowej reguły wykazała zero konfliktów pełnych QS/world
między potwierdzonymi próbkami we wszystkich pięciu capture. Dla NPC 888
potwierdzone kopie dają 62 kości źródłowego rigu, zamiast poprzednich 57:
Hips, Spine, LeftUpLeg, RightUpLeg i Spine1 nie są już mieszane z niepotwierdzoną
nowszą kopią CPU. To analiza istniejących danych, nie próba runtime 0.21.0.

Wydanie: kolektor 0.21.0, REDGraph 0.6.0+cvdc.16, skinning API 5, JSON23.
Build ABI 2, mask API 6, owner API 1, upstream i SDK bez zmian. W grze sprawdzić
kilka F8 z ciałem/twarzą i ruchem: odzyskane próby mają status GPU 1 oraz
rzeczywisty późniejszy evidence_draw_id, a odrzucone wcześniejsze drawy pozostają
w attempts. Brak obsługi musi podać dokładny reason/hash. Szkielet i checks
muszą korzystać wyłącznie z potwierdzonych kopii, bez wyciszania konfliktów.

Weryfikacja lokalna 2026-11-11: końcowy kod kompiluje się w Debug i Release x64
przez istniejącą solucję Visual Studio. Sprawdzono CRC ZIP, oba DLL PE x64,
zgodność z Release oraz manifest cvdc.16/API5. ZIP ma sześć plików: dwa DLL,
trzy licencje, manifest; nie zawiera PDB, INI, logów ani bytecode gry.
Pozostały wcześniejsze ostrzeżenia upstream C4996 u8path. Próby runtime 0.21.0
nie wykonano. SHA256 paczki: `1a2b1f78d46a117703ff47eb74b61271142548fde3238c5ab5bf980926b7b569`.

### Wynik próby 0.21.0 — 2026-11-12, sesja 00:38:26

Przeanalizowano pięć kompletnych capture JSON23: 00:39:38, 00:39:41, 00:39:47,
00:40:00 i 00:40:08. Log potwierdza host cvdc.16. Łącznie 225 próbek CPU ma
status 1 / etap 9; 210 uzyskało dokładne potwierdzenie GPU, 15 pozostało
nieobsługiwanych. Nie wystąpiły różnice palet ani błędy world/readback/resolve.

Ponawianie odczytu działa w runtime: 19 grup miało więcej niż jedną próbę,
18 odzyskano z dokładnym dowodem z późniejszego drawu. Pierwszy capture:
13/13 odzyskanych; drugi: 5/6. W pozostałych trzech nie było ponowień.
Dla wszystkich odzyskanych grup evidence_draw_id wskazuje późniejszy draw
z nagraną kopią, a wcześniejsze odrzucenia pozostają w attempts.

Wszystkie 15 końcowych odrzuceń mają dokładną przyczynę vertex_shader_not_audited:

| VS hash | Próbki bez dowodu GPU | Zaobserwowane komponenty |
| --- | ---: | --- |
| 561b0b667147c6617339376c8fffaa0e | 8 | odzież, biżuteria, cyberramię, buty |
| 80dfaee119dc993f08541842ff3df35e | 4 | włosy/nakrycia głowy/dodatki |
| a24e5c533c183fad37c07314026b3898 | 3 | basehead i wariant głowy |

Pełny rejestr zawiera 36 odrzuconych prób, także poprzedzających udane odczyty:
27 dla VS 561b..., 4 dla 80df..., 3 dla a24e..., 2 dla cc9ebc03c4d76c02d47f04032e1c6cc0.
Ostatni VS nie pozostawił końcowego braku dowodu. Nie rozszerzono whitelisty.

Kontrola JSON nie wykazała niespójności liczników/null, nazw i rodziców rigów,
pochodzenia dostępnych kości ani powiązań potwierdzonych sekwencji/drawów.
W 77 zestawach checks (56 root, 13 face_rig i 8 dodatkowych) wszystkie dostępne
pozycje pochodzą z właściwych próbek GPU tego NPC i źródłowego rigu.
Animated0506 u NPC 819 ma jawnie zero dostępnych kości i jedną wykluczoną próbkę.

Cztery capture nie zawierają konfliktów. W pierwszym NPC 782 ma dwa konflikty
root: Neck1 (indeks 19) i Head (22), zatem 60 dostępnych kości zamiast 62.
Próbki GPU mają IDENTYCZNE pełne QS dla tych kości i ten sam licznik silnika
19032, ale inny world render proxy. Czapka h1_003_ma_hat__beanie4819 jest
przesunięta względem ciała t0_000_ma__c_base_full9394 i oczu heb_006_ma_c__middle
o (+0.00411224365, -0.00283813477, 0) m, około 5 mm. Obrót world jest identyczny.
Każdy world jest osobno potwierdzony z GPU. Konflikt wynika więc z przekształcania
wspólnej pozy przez różne transformacje siatek, a nie z różnicy QS. Nie zakładamy
bez dalszego rozpoznania, czy offset wynika z ustawienia akcesorium czy aktualizacji
proxy. Nie zwiększać tolerancji ani nie wybierać arbitralnie pierwszej siatki.

Przejrzano wizualnie wszystkie pose_check po DLSS: ciała, twarze, pozycje siedzące
i idący NPC pasują do obrazów bez widocznego systematycznego przesunięcia.
Kości odrzucone i niepotwierdzone pozostają niedostępne. Mask overlap nie jest
samodzielnym dowodem synchronizacji/zasłonięcia. Log kolektora nie ma error/warning
ani błędów zapisu; REDGraph nadal zgłasza znane ograniczenie publicznej subskrypcji
mesh proxies 4096, bez dowodu związku z opisanymi brakami.

Wniosek: retry, dokładne powody i odsunięcie niepotwierdzonego CPU od nakładki
zostały potwierdzone. Etap pozostaje częściowy: potrzebny audyt trzech konkretnych
VS oraz ustalenie jednej poprawnej transformacji szkieletu bez przenoszenia na niego
różnych przesunięć siatek/akcesoriów. Nie wprowadzano zmian kodu ani nowej paczki
w ramach tej analizy. Usunięto tymczasowe podglądy DDS.

## Zbiorczy audyt cache VS — 0.22.0 / cvdc.17

Zakres zaakceptowany: audyt obu lokalnych cache gry 2.5, rozszerzenie odczytu
palet o statycznie zweryfikowane warianty i jedna wspólna paczka. Nie obejmuje
zmiany transformacji szkieletu/akcesoriów (konflikt NPC 782 około 5 mm),
rozszerzania masek ani akceptacji shaderów PS bez audytu.

### Źródła i identyfikacja

Zbadano pliki engine/shader_final.cache oraz engine/staticshader_final.cache
z instalacji użytkownika. Cache i katalog nie są pobierane podczas buildu.
Tożsamość audytu zachowuje manifest UPSTREAM.json w repozytorium i paczce:

| Cache | Bajty | SHA256 |
| --- | ---: | --- |
| shader_final.cache | 176912852 | `fcce67714691edfac0e19282b28062d57612c2d87dfbb6638550629756417b26` |
| staticshader_final.cache | 16192446 | `768511fc012197f21b460cf363187d59cb9c44fa6b1a0840a1ac5e4032ef62b4` |

Rozpoznano kontenery DXBC/DXIL przez magic, rozmiar, granice tablicy chunków
oraz ich payloadów. Shader identity pochodzi z chunku HASH, nie checksumy
nagłówka DXBC. Program kind w DXIL wybiera VS. Wszystkie powtórzenia tego
samego HASH miały identyczny pełny kontener (SHA256), bez konfliktów treści.
Nie twierdzimy, że jest to parser wszystkich przyszłych formatów cache.

| Zbiór | Wynik |
| --- | ---: |
| Kontenery shader_final.cache | 20109 (14672 VS + 5437 PS) |
| Kontenery staticshader_final.cache | 906 (63 VS + 136 PS + 629 CS + 78 library) |
| Unikalne kontenery VS w obu plikach | 4388 |
| VS z INSTANCE_SKINNING_DATA | 3071 |
| Bez tej semantyki, poza obecną ścieżką | 1317 |
| Zweryfikowane dla odczytu palety | 2369 |
| Brak pojedynczego raw SRV t10 | 682 |
| Nieudowodnione wyrażenie adresu | 8 |
| Nie wszystkie bieżące wiersze wpływają na SV_Position | 12 |

3071 kandydatów zdeasemblowano Windows SDK DXC 10.0.22621.0; wszystkie
wywołania zakończyły się poprawnie i HASH zgadzał się z wynikiem DXC.

### Warunki dopuszczenia

Audyt kwalifikuje wyłącznie odczyt palety, nie pokrycie materiałów ani całą
rekonstrukcję wierzchołków. Sprawdzono w IR:

1. VS deklaruje pojedynczy raw/byte SRV t10, tworzy jego bezpośredni handle
   i używa rozpoznanych BufferLoad.i32. Ścieżki UAV/zapisów nie są dopuszczane.
2. Identyfikatory loadInput wynikają z metadanych sygnatury, nie nazwy lub numeru
   fizycznego rejestru. Rozróżnia się skin.x (bieżąca baza), skin.y (stride)
   i skin.z (poprzednia baza). Poprzednie wiersze nie zastępują dowodu bieżących.
3. Adresy znormalizowano w arytmetyce uint32: current/previous base + index*stride
   + 0/16/32. W rozpoznanych rodzinach stride pochodzi z skin.y. Dla indeksów
   bezpośrednich są to BLENDINDICES; dla przeliczanych dopuszczono zamkniętą
   ścieżkę całkowitą z wejść BONEINDEX/BLENDINDICES i danych CBV, w tym bitcast
   metadanych masek, Countbits, przesunięcia, select i IMax. Nieznany dostęp
   do pamięci lub nierozpoznane wyrażenie nie staje się domyślnie poprawne.
4. Każdy bieżący blok ma trzy wiersze spod offsetów 0, 16 i 32. Dodatkowy
   przegląd 47433 instrukcji ładowania t10 potwierdził po cztery ekstrakcje
   DWORD z bitcast do float; nie pomylono danych całkowitych z macierzami.
5. Przepływ danych od wszystkich trzech bieżących wierszy do zapisu SV_Position
   musi istnieć. Sam wpis w resource table lub użycie wyłącznie poprzedniej
   palety/normalnych nie wystarcza. Nieznane przypadki pozostają poza katalogiem.

Rodziny dopuszczone: 1262 VS z czterema bezpośrednimi indeksami, 988 z ośmioma
oraz 119 z jednym indeksem przeliczanym, m.in. przez rank masek bitowych.
Wszystkie dotychczasowe 67 VS spełniły warunki zbiorczego audytu. Rozszerzenie
obejmuje zatem 2302 dodatkowe hashe, bez automatycznego dopuszczenia całego cache.

Obecne trzy blokujące VS są zweryfikowane:

| VS | Bieżące/przeszłe ładowania wierszy | Indeksy |
| --- | --- | --- |
| 561b0b667147c6617339376c8fffaa0e | 24 / 24 | 8 bezpośrednich |
| 80dfaee119dc993f08541842ff3df35e | 12 / 12 | 4 bezpośrednie |
| a24e5c533c183fad37c07314026b3898 | 24 / 24 | 8 bezpośrednich |

### Integracja i ograniczenia

Istniejący PaletteVertexShaders w instance_mask.cpp zawiera 2369 posortowanych
HASH identyfikatorów; binary_search zastępuje liniowe wyszukiwanie przy tworzeniu
PSO. Nie dodano drugiej kopii katalogu ani runtime pobierania/kompilowania kodu.
SHA256 katalogu (posortowane małe hex, jeden hash + LF na wiersz):
`b9783dd626a8d928f8b3d424a40befe0771ad3b81f0909b7842b234f94b3f2ce`.
Manifest zapisuje politykę audytu, liczby i sumy źródeł. Nie zawiera bytecode.

Runtime nadal wymaga audytowanego VS, rzeczywistego IA uint4 na +48 w tym samym
strumieniu co trzy float4 world, stride 64, znanego zasobu/stanu, t10 z właściwej
sterty, poprawnego grafu i view/frame, fence/markera, pełnych bajtów palety/world
oraz QS × właściwe inverse-bind. Budżety, retire, retry i odrzucanie przy błędzie
nie zostały zmienione. Nie zwiększono whitelist ReadOnlyVs/ReadOnlyPs masek.
Audyt VS nie znosi pomijania PS z UAV, blendingiem czy nieznanym stencil.

Nowe ubranie używające dopuszczonego VS nie wymaga ręcznego dodania jego nazwy.
Nowy VS z moda lub aktualizacji nadal może wymagać osobnego audytu; nie obiecujemy
obsługi nieznanych shaderów ani wszystkich przyszłych wersji gry. Statyczny audyt
nie potwierdza właściwego layoutu/stanu każdego rzeczywistego drawu.

Wydanie: kolektor 0.22.0, host cvdc.17; skinning API 5, JSON23, build ABI 2,
mask API 6 i owner API 1 bez zmian. W grze sprawdzić sceny z odzieżą, głowami,
włosami/dodatkami i ruchem. Dotychczasowe 15 odrzuceń powinno przejść bramkę
VS; dalsze kontrole mogą nadal odrzucić nieobsługiwany layout lub stan i muszą
zachować dokładny powód. Konflikt transformacji akcesorium pozostaje osobny.

Weryfikacja lokalna 2026-11-12: Debug i Release x64 zbudowano przez istniejącą
solucję Visual Studio. Sprawdzono sortowanie/unikalność i sumę 2369 wpisów
z manifestem, obecność trzech wymaganych VS, CRC ZIP, oba DLL PE x64 oraz ich
zgodność z Release. Paczka ma sześć oczekiwanych plików i manifest audytu,
bez bytecode/cache gry, deasemblacji, PDB, INI i logów. Pozostały wcześniejsze
ostrzeżenia upstream C4996 u8path. Nie przeprowadzono próby 0.22.0 w grze.
SHA256 paczki: `14817cec21cdae4e9c15af411708dfc12ec60cd66a9b62806b15712c8c54ae5c`.
Usunięto robocze kontenery/deasemblacje/raporty audytu, staging CPack i ZIP 0.21.0;
zachowano dane użytkownika oraz standardowe cache builda.

### Wynik próby 0.22.0 — 2026-11-12, sesja 01:21:21

Przejrzano trzy kompletne capture JSON23: 01:22:36 (44 próbki), 01:23:33
(78 próbek), 01:24:00 (283 próbki). Host potwierdza cvdc.17. Wszystkie 405
próbek mają CPU status 1 / etap 9 i GPU verified_exact_palette_and_instance_world.
Brak różnych słów palety, błędów world, odrzuceń admission, błędów resolve,
niejednoznaczności i prób wymagających retry. Obie globalne flagi dowodu GPU
mają true w zadeklarowanym zakresie eksportowanych próbek we wszystkich trzech
capture. Nie rozszerzać tego na wszystkie materiały ani dokładność temporalną DLSS.

Trzy wcześniej blokujące VS rzeczywiście przechodzą pełną kontrolę runtime:
561b0b667147c6617339376c8fffaa0e — 13 próbek; 80dfaee119dc993f08541842ff3df35e — 7;
a24e5c533c183fad37c07314026b3898 — 1. Łącznie 21 potwierdzonych próbek.
Nie tylko usunięto status unsupported: każda ma dokładne pełne porównanie GPU.
Nie oznacza to runtime walidacji wszystkich 2369 wariantów katalogu.

JSON zachowuje właściwe powiązania NPC/source component/rig, nazwy/rodziców,
pełną domenę rigów, liczniki i null. Wszystkie dostępne pozycje checks[]
zgadzają się z właściwą potwierdzoną kopią skinningu, bez domieszki CPU.
W 84 zestawach checks jest 42 root, 27 face_rig i 15 rigów dodatkowych.
Żaden zestaw nie zgłasza konfliktu nazwanych kości ani wykluczonej próbki GPU.

W przechwyceniach występuje odpowiednio 3, 11 i 28 widocznych NPC; wszyscy mają
potwierdzone dostępne kości ciała. Osobny dynamiczny face_rig ma 3, 6 i 18 NPC.
Pozostałe 15 wystąpień ma tylko zredukowany root (18 dostępnych kości), przy
załadowanej i włączonej definicji face_rig, ale bez potwierdzonej obserwacji tego
komponentu jako źródła skinningu. Jest to zgodne z możliwością uproszczonego
renderowania/LOD, lecz same dane nie dowodzą konkretnego poziomu ani przyczyny.
Definicja statyczna nie jest dynamiczną pozą twarzy i nie może jej uzupełnić.
Przykład NPC 2002: face_rig/rig_5 załadowany, runtime source ID null; brak checks
tego face_rig. Trzeba zachować jawny zakres/brak zamiast deklarować pełną twarz.

Częściowe dane nadal są prawidłowo dostępne: NPC 1954 ma 23/71 kości root
oraz 11/344 face_rig, bez konfliktu. NPC 2628 ma 61/71 root; wśród braków jest
Head, mimo dostępnego osobnego face_rig 286 kości. Nie sklejać obu hierarchii
po nazwie i nie dopisywać brakującego Head z reference pose.

Przejrzano wizualnie wszystkie trzy pose_check na RGB po DLSS, w tym pieszych
w ruchu i grupę wokół ogniska. Widoczne ciała i twarze pasują bez systematycznego
przesunięcia. Punkty poza maską, np. przy zasłonięciu, nie są dowodem błędu pozy.
Log kolektora nie zgłasza error/warning ani błędów zapisu. REDGraph ma znane
ostrzeżenie publicznej subskrypcji mesh proxies 4096, bez wykazanego wpływu na
te 405 poprawnych porównań.

Wniosek: rozszerzenie katalogu skinningu jest potwierdzone w runtime dla
zaobserwowanych wariantów. W tej serii nie odtworzono konfliktu world NPC 782
z 0.21.0, ale kod wyznaczania transformacji nie został zmieniony: znane 5 mm
różnicy czapka/ciało pozostaje do rozpoznania. Do domknięcia zakresu szkieletów
trzeba też jawnie określić brak osobnej dynamicznej twarzy i częściowe kości,
a nie utożsamiać globalnej flagi poprawnych próbek z pełną domeną wszystkich rigów.
Nie zmieniano implementacji ani paczki w tej analizie; usunięto robocze podglądy.

## Rozpoznanie world rigu i siatek — propozycja, bez implementacji

Na prośbę użytkownika przeanalizowano różnicę czapki i ciała NPC 782 z capture
2026-11-12_00-39-38_D1147B7C-4BA0-4208-9357-C710FDB21DA4. To propozycja zakresu
do uzgodnienia; nie zmieniono kodu, API, manifestu ani nie zbudowano nowej paczki.

### Potwierdzone obserwacje

Neck1 i Head mają identyczne pełne QS w potwierdzonych próbkach GPU. Macierze
3x3 world czapki, ciała i oczu są identyczne. Translacja czapki różni się o
(+0.00411224365234375, -0.002838134765625, 0) m. Po odwróceniu wspólnego obrotu
jest to około (+0.00000282434, +0.00499655392, 0) m: niemal 5 mm w lokalnym Y.
Nie jest to argument za zwiększeniem progu konfliktu ani stałą korekcją 5 mm.

Zapisany world komponentu animowanego root 0f6239cf5d28b000 ma dokładnie tę
samą pozycję co world ciała i oczu. Nie jest to dotąd dowód synchronizacji
world źródła z rendererem: pole obserwowano przy Sample i ma status unverified.
Czapka i ciało są GarmentSkinnedMeshComponent; oczy SkinnedMeshComponent.
Wszystkie trzy mają potwierdzony ten sam rzeczywisty source component i rig_4.
Źródło przesunięcia (lokalny offset/binding albo inne zdarzenie aktualizacji)
nie zostało odczytane w starym capture. Nie przypisujemy mu semantyki na podstawie
nazwy czapki, jej typu ani samej wartości 5 mm.

### Statyczne punkty integracji 2.5

SDK IPlacedComponent ma parentTransform +90, localTransform +c0, worldTransform
+e0. AnimatedComponent dziedziczy ten układ przez ISkinableComponent; istniejący
source-dispatch 325580 identyfikuje źródło i iteruje jego runtime bindingi.

Natywne 3281a4 bierze transform z komponentu +e0, buduje descriptor z pozycją,
orientacją i jednostkową skalą, następnie wywołuje slot +298. W zwykłych
Skinned/Garment odczytane vtable kierują na 328664, a w rozpoznanym Morph vtable
30495b8 slot +240 też ma 3281a4, ale slot +298 jest bfc97c. Obie ścieżki mają
przekazanie do 32d3bc; 32d400 kopiuje pozycję/orientację/skalę do komunikatu
aktualizacji render proxy. Istnieją także alternatywne gałęzie 3dbbdc i cold paths:
nie wolno uznać ich za obsłużone tylko na podstawie wspólnego punktu wejścia.
To dowód statycznego przepływu danych, nie jeszcze walidacja nowego hooka runtime.
Nowe rozpoznane punkty trafią do engine_250.hpp dopiero przy implementacji.

### Proponowany sposób

Rozdzielić world źródłowego komponentu animowanego (W_source) od rzeczywistego
world konkretnej rysowanej siatki (W_mesh_GPU). W tej samej konwencji kolumnowej:
P_skeleton_world = W_source * P_model; P_mesh_world = W_mesh_GPU * P_model.
QS/mapowanie kontrolujemy w przestrzeni właściwego rigu, przed użyciem world
poszczególnych ubrań. Ciało i głowa nadal zachowują odrębne źródła i rig_id.

W_source nie może być pozycją encji NPC, arbitralnie wybranego ciała, średnią
world siatek ani późniejszym odczytem na wątku gry. Trzeba obserwować publikację
transformacji do renderera, zachować jej wersję/identyfikator i powiązać ją
z tą samą instancją/drawem, którego world jest już sprawdzany z GPU. Wiek palety
QS oraz publikacji world może być różny; wybranie starszej palety nie uprawnia
do wybrania world z chwili tej próbki ani do przypisania późniejszego world wstecz.

Dla obsługiwanej rzeczywistej ścieżki parentTransform/bindingu kopiować niezależne
lokalne transformacje i identyfikatory powiązań między źródłem i skin targetem.
Ich złożenie z W_source musi odtworzyć transformację faktycznie opublikowaną dla
siatki i zweryfikowaną przez GPU, przy zachowaniu rozpoznanego pakowania float
oraz fixed-point. Relatywna macierz policzona tylko jako inverse(W_source)*W_GPU
może być pomiarem różnicy, ale nie dowodem pochodzenia ani poprawności world.
Nie usuwać offsetu czapki z obrazu/maski ani nie wpisywać korekcji 0.005 na sztywno.

Jeśli nie rozpoznano bindingu, czasu publikacji lub wariantu transformacji,
canonical world ma jawny status niepotwierdzony/null; poprawne obrazy, per-mesh
world i dowód palety pozostają zachowane. Potwierdzenie GPU palety nie jest
nowym potwierdzeniem W_source. Sprzeczność pozy model-space lub niezrekonstruowany
world pozostaje błędem, bez uśredniania i zmiany dotychczasowej tolerancji.

### Proponowane pliki i kryteria

- instance_owners.cpp/.hpp, engine_250.hpp: pasywna obserwacja źródła, bindingów
  i przekazania transformacji; powiązanie z życiem proxy i istniejącym append/draw.
- rg_host.h, host.cpp: wersjonowany kontrakt kopii world/source/mesh, statusów
  i dowodu publikacji. Bez zmiany istniejącego ogólnego API innych klientów.
- game_collector.cpp/.hpp: przypięcie faktycznych komponentów/bindingów i zasobów
  na wątku gry; writer otrzymuje wyłącznie własne kopie. Bez Load/Fetch.
- render_collector.cpp/.hpp: transport zamrożonej kopii i osobnych statusów dowodu
  palety/world. Zachowanie limitów, timeout i retire.
- capture.cpp: jeden szkielet model-space na source component/rig, world z W_source,
  osobne per-mesh projekcje/offsety kontrolne, jawne braki. Bez sklejania rigów
  po nazwach. Zachować dotychczasowe surowe dane.
- Przy zatwierdzonej implementacji: rewizja/API hosta i schemat danych stosownie
  do kontraktu, AGENTS.md, manifest oraz specyfikacja/dokumentacja.

Kryterium próby: odtworzenie relacji source/binding/published mesh world/GPU bez
zwiększenia tolerancji, poprawne ruchome NPC, nieidentyczny world akcesorium
zachowany jako właściwość siatki, wspólne QS bez fałszywego konfliktu Neck1/Head.
Brak takiego dowodu nie może zostać oznaczony jako rozwiązany tylko dlatego,
że nakładka wygląda dobrze. Zakres ma obejmować działającą integrację i jedną
paczkę, nie wyłącznie kolejny odczyt diagnostycznych adresów.


## World szkieletu oddzielony od siatek — 0.23.0 / cvdc.18

Implementacja korzysta z istniejących plików. engine_250.hpp zawiera sprawdzone
statycznie punkty nowej ścieżki 2.5; wymagają próby runtime:

- 32a844: natywna propagacja parent/child. TLS zachowuje kontekst przy rekursji.
- 32a97d -> 93a638: setter dziecka, wyłącznie po udanym binding vtable+D8.
  Wymagamy zgodnej referencji parentTransform+90 i pary child/binding w tablicy
  rodzica +a0 (wpis 32 B, count +ac). Źródło musi być faktycznie zarejestrowanym,
  przypiętym komponentem animowanym/rigiem, nie encją NPC ani nazwą komponentu.
- 93a697 -> 32a758: oryginalne Compose. Kopiujemy niezależny local dziecka +c0,
  world źródła +e0 i rzeczywisty wynik natywnego złożenia. Rozpoznany bezpośredni
  binding musi zwrócić dokładnie source world (fixed position + quaternion).
  Nie rekonstruujemy offsetu przez inverse(source)*mesh. Padding nie jest danymi.
- 32d400: kopia oryginalnego payloadu publikacji proxy (world i unit scale).
  Wynik Compose musi być identyczny z world dziecka i payloadem publikacji.
- 2e78c20: faktyczny setter macierzy render proxy. Kopiujemy wejściowy payload
  i wynikowe 48 B proxy+18. Dopasowanie obejmuje proxy, jego generację, komponent,
  epoch i identyczne position/quaternion/scale. Równe publikacje są równoważne
  tylko przy tym samym źródle, source world i lokalnym transformie; inaczej status
  ambiguous_equal_publication_payloads. Nie wybieramy po QPC ani bliskości macierzy.
- Append zamraża ostatni rzeczywiście odebrany wynik, o ile wszystkie 48 B proxy
  nadal są identyczne. Dotychczasowy odczyt IA GPU musi potwierdzić ten sam world,
  paletę, właściwe QS, graf, marker i fence. Wybór starszej wersji palety nie
  podmienia world na późniejszy ani na world z czasu UpdateSkinning.

publication_sequence identyfikuje lokalny, równoważny dowód publikacji;
consumption_sequence identyfikuje obserwację konkretnego wywołania settera.
Nie są to silnikowe identyfikatory pakietu kolejki. Łączymy dokładne payloady,
a nie adresy tymczasowych komunikatów. Nie rozstrzygamy między identycznymi
payloadami, które prowadzą do różnych source world/local lub źródeł.

Obsługiwany jest bezpośredni binding źródło -> skin target ze skalą jednostkową
oraz publikacja przez 32d400. Slot/bone binding zwracający inny world, pośrednie
łańcuchy, alternatywna publikacja i nierozpoznane układy pozostają jawnie
nieobsługiwane. Nie deklarujemy pokrycia tych gałęzi na podstawie wspólnego
settera. Brak world nie odrzuca poprawnych obrazów ani dowodu palety.

API skinningu 6 dodaje własną kopię rg_skinning_world. JSON24 zachowuje
proxy_world_at_append_3x4 i mesh_world_position/mesh_post_dlss_uv_depth, a osobno
zapisuje skeleton_world, source/local fixed positions i quaterniony, status
oraz numery publikacji/odbioru. world_position i overlay używają wyłącznie
potwierdzonego source world; przy braku dowodu są null/niedostępne.
Globalna skeleton_world_draw_link_verified jest niezależna od flag palety/QS.
Kontrola pełnych QS wspólnych kości i dotychczasowe 1 mm w world nadal obowiązują.
Nie zmieniono tolerancji palet ani shaderów, masek, włosów czy synchronizacji DLSS.
Nowe rejestry mieszczą się w istniejącym CPU 64 MiB; overflow odrzuca capture.
Anulowanie/nowe okno usuwa rejestry, bez pozostawiania wskaźników w kliencie.

Istniejące przypięcia game_collector wystarczają: źródła/rigi trzyma kolektor,
a child/binding podczas callbacku posiada natywny propagator. Nie tworzymy
nowych uchwytów na workerze ani nie zmieniamy grafu/animacji/transformacji gry.
Nowe hooki sprawdzają PE, 20 B prologów i wskazane callsites; niepełne założenie
odłącza cały nowy zestaw i wyłącza canonical overlay, zachowując obrazy/palety.

Próba do wykonania: NPC w czapce (w tym ruch/obrót), zwykłe ciało i bliska głowa.
Wymagamy source world status 1 + GPU status 1, zachowanego różnego world siatki
przy zgodnych QS i braku fałszywego konfliktu Neck1/Head. Inne statusy należy
zinterpretować przed deklaracją zakończenia etapu. Nie wykonano tej próby w grze.

### Weryfikacja wydania 0.23.0

Debug i Release z Visual Studio/MSBuild zakończone poprawnie. Sprawdzono lokalny
PE: pięć prologów, trzy bezpośrednie callsites i slot +90 vtable render proxy.
Konwencja quaternion -> world sprawdzona na historycznych danych NPC 782:
maksymalna różnica współczynników 3x3 względem macierzy siatki = 1.63e-8.
Nie jest to próba runtime nowych hooków ani dowód dla nowych capture.

ZIP ma sześć plików; każdy jest bajtowo zgodny z drzewem Release. Manifest:
cvdc.18 / skinning API 6 / mask API 6 / owner API 1 / build ABI 2.
CyberpunkVisionDataCollector-0.23.0.zip: 698647 B, SHA256
4fa6cdb96dd2ea96f1d812a57b7720538394da0da97c53cb46128fac1f4eadfd.
Usunięto starą paczkę 0.22.0; staging CPack zawiera tylko bieżącą wersję.
Nie instalowano buildu do gry ani nie wykonywano próby F8.


## Naprawa crasha startowego — 0.23.1 / cvdc.19

Raport z sesji 2026-11-12 02:34:00: access violation c0000005 w EXE+32d3ef,
rcx=cccccccccc000000, jeszcze przed F8. Sender 32d3bc zapisuje handle w R10,
wywołuje konstruktor 32d400, po czym używa [r10+8] jako odbiorcy kolejki.
Natywny konstruktor nie zmienia R10. Detour C++ z 0.23.0 mógł go zmienić,
ponieważ R10 jest volatile w standardowym Windows x64 ABI. Weryfikacja PE/prologu
nie wykrywa tego rodzaju niezgodności. Przyczyna jest w nowym hooku kolektora.

Usunięto detour 32d400; obserwacja obejmuje cały sender 32d3bc o czterech
argumentach. Natywny sender i konstruktor wykonują się razem w oryginalnym
kodzie dokładnie raz, również bez aktywnego capture. Obserwacja kopiuje dane
wejściowe sendera przed zakolejkowaniem (żeby uniknąć wyścigu z odbiorem).
Prolog konstruktora i call 32d3e1 nadal są sprawdzane, bez modyfikacji helpera.
To kopia payloadu wejściowego zweryfikowanego sendera, nie odczyt stosowego
pakietu po wykonaniu konstruktora. Odbiór renderera nadal wymaga identyczności
całego payloadu world/scale, właściwego proxy/generacji/epoch i jednoznacznego
source world/local; append i GPU nadal sprawdzają rzeczywistą macierz instancji.

Usunięto także globalny detour leaf Compose 32a758 (43 bezpośrednich callerów).
Czysta funkcja składa własne kopie source world i child-local, a wynik musi
być identyczny z world rzeczywistego dziecka i wejściem sendera. Ponownie
kontrolujemy parentTransform, local, źródło i przypięty rig przy publikacji.
Nie modyfikujemy animacji ani transformacji gry. Native call 93a697, prolog
Compose i pozostałe kontrole pozostają sprawdzane. Nie zwiększono tolerancji.

Zestaw ma teraz cztery hooki: propagator, setter dziecka, sender, setter proxy.
Sprawdzono obu bezpośrednich callerów settera proxy (2ea4754 i 2ebe13c): stan
potrzebny po call jest w nonvolatile RBX/RDI, bez zależności R10/R11/XMM volatile.
Setter dziecka i propagator zawierają nieznane wywołania wirtualne; sender
wywołuje wirtualną kolejkę, więc nie są leaf helperami z zawężonym clobber set.
Zakładanie i odpinanie używa tych samych czterech RVA; brak starego detoura.

Wydanie: 0.23.1 / cvdc.19, API i JSON24 bez zmian. Zachowujemy maski, włosy,
shadery i dowód palet. Próba uruchomienia gry oraz F8 z nową paczką pozostaje
po stronie użytkownika; nie uznajemy samej kompilacji za potwierdzenie naprawy runtime.

Weryfikacja wydania: Debug i Release zbudowane poprawnie; sześć plików ZIP
zgodnych bajtowo z Release, manifest cvdc.19. Sprawdzono sześć prologów,
pięć callsites oraz zgodność czterech punktów attach/detach. Nie ma już detourów
konstruktora ani Compose. Nie uruchamiano gry; potrzebna nowa próba startu i F8.


## Właściwy odbiór kolejki i zachowanie przyczyn — 0.23.2 / cvdc.20

Cztery capture 0.23.1 z 2026-11-12 02:43:13/19/26/32 są complete, mają łącznie
238/238 próbek z dokładnym dowodem GPU (paleta + world siatki) i zero potwierdzonych
source world. Każda ma status8 mimo zerowych eventów publikacji i odbioru. Overlay
zawiera wyłącznie biały kontur, bez cyjanowych szkieletów. Nie dowodzi to zgodności
szkieletu ani rozwiązania konfliktu czapki. Crash startowy nie powtórzył się w tej sesji.

Błąd integracji: obserwowaliśmy 2e78c20, osiągane przez Mesh vtable+90 -> 2e7795c
-> 2ea4714. Bieżąca kolejka używa 32daa0; call 32dbc6 wywołuje Mesh vtable+88
-> 29aa60 -> tail 29ab0d do 32be4c. Ten helper sam zapisuje proxy+18..44 i nie
wywołuje 2e78c20. Należało zweryfikować rzeczywisty łańcuch kolejki, a nie tylko
znaleźć dowolny zapis macierzy. Zera w JSON nie dowodzą braku publikacji: eksport
numeru publikacji przechodzi przez rekord odbioru, którego tutaj nie było.

Naprawa w istniejących plikach:
- engine_250.hpp: receiver 29aa60, prolog 20 B, guard sześciobajtowego wywołania
  wirtualnego +88, Mesh vtable i skoku do 32be4c. Nie hookujemy niskiego helpera,
  konstruktora ani Compose. Znany caller kolejki wraca pod 32dbcc.
- instance_owners.cpp: hook bool(proxy,bounds,descriptor), wszystkie trzy argumenty
  oraz wynik oryginału są przekazywane bez zmian, dokładnie jeden call. Kopia
  descriptor przed call, rzeczywisty proxy world po call. Bool nie jest dowodem
  sukcesu provenance. Ledger/append/GPU sprawdzane nadal bez tolerowania różnic.
- Wariant 32dbce -> 401290, z syntetycznym world wielu instancji i call +88 pod
  40147f, pozostaje jawnie nieobsługiwany dla source world. Inni callerzy także.
  Nawet identyczny payload nie promuje takiego odbioru do normalnej publikacji.
- Brak wpisu odbioru ma status0. Odbiór bez dopasowanej publikacji ma status6
  oraz numer odbioru. Błąd przy publikacji poza rozpoznanym bindingiem nie jest
  już zastępowany pustym statusem work. Kontrola tożsamości w resolve działa
  tylko na poprawnym dowodzie, zamiast przerabiać każdy brak na status8.
- status8 = source identity changed; 10 = proxy world changed after consumption;
  11 = conflicting world evidence between appends; 12 = read failed. Przejścia
  append/resolve nie nadpisują wcześniejszych odrzuceń. observation_status jest
  niezmienną przyczyną z odbioru (0, jeśli go nie obserwowano). Konflikt nie
  ukrywa się przez zerowanie błędów ani wybór późniejszej wersji world.
- rg_host.h/render_collector: skinning API7 nadaje dawnemu zarezerwowanemu polu
  znaczenie observation_status; klient kopiuje je do własnych danych. JSON25
  eksportuje oba statusy oraz null dla nieobecnych zdarzeń/source ID. Zachowujemy
  source world, world siatek, projekcje kontrolne i pełny dowód palety.

Nakładka nadal wymaga source world status1 ORAZ dokładnego dowodu GPU/prawidłowych
QS i końcowego przypięcia komponentu/rigu. Nie zwiększono tolerancji, nie zmieniono
maskowania, shaderów ani danych źródłowych. CPU64/GPU64 MiB, retire, fence, graf
oraz warunki odrzucenia capture pozostają zachowane. Nie dodano nowych plików
kodu ani testów. Wydanie 0.23.2 / cvdc.20 / skinning API7 / JSON25; mask6,
owner1 i build ABI2 pozostają bez zmian. Poprawność runtime wymaga nowego F8.

Weryfikacja wydania: Debug i Release poprawne; sześć plików ZIP zgodnych bajtowo
z drzewem Release, manifest cvdc.20/API7. Kontrola sześciu prologów, obu callsites
+88, vtable Mesh, tail-jump oraz tego samego zestawu attach/detach przeszła.
Nie hookujemy Compose ani konstruktora; nie ma już hooka 2e78c20.
ZIP: 699014 B, SHA256 56960e8aa272256c2228163f8552789f3850d332edf4f6a7ca045f9f256c32f0.
Usunięto poprzedni ZIP 0.23.1; staging zawiera wyłącznie 0.23.2. Nie instalowano
paczki do gry ani nie wykonano F8. Wymagane kolejne przechwycenia NPC w ruchu,
czapek i bliskiej twarzy, z kontrolą status1 source world + GPU i nakładki.


## Obie drogi publikacji world — 0.23.3 / cvdc.21

Dwa capture 0.23.2 z 03:19:39/46 mają 179/179 dokładnych dowodów palety/world
siatki GPU oraz 179 obserwacji odbioru +88, lecz każda ma status6: brak pasującej
publikacji. Nakładki zawierają tylko białe kontury. Obserwacja odbioru i zachowanie
statusu zostały potwierdzone tą próbą; source world pozostawał niepotwierdzony.

Rozpoznano pominięty sender 3dbbdc. Native 328664 wybiera go dla aktywnego
skinned/garment z dostępnym obiektem skinningu i dodatnią liczbą wpisów (zależnie
też od maski flag +12a); call 3286f4. Rozpoznany morph ma odpowiednik bfc9d9.
Map 298860 zapisuje liczbę wpisów pod +112 obiektu skinningu; metoda 930fd0
zwraca ją do deskryptora aktualizacji. Obserwowane próbki mają dodatnie palety
oraz enabled=true. Nie zapisaliśmy flag wyboru sendera dla każdej starej próbki,
więc nie przypisujemy retrospektywnie całej grupie konkretnej gałęzi runtime.

Oba sendery używają queue vtable+80, statycznie zidentyfikowanego handlera
32c058. Zwykły komunikat ma proxy+0, world+10 i bounds+40; handler kopiuje world
bez zmiany wartości pod +20 wpisu kolejki 128 B, a bounds pod +50. Receiver
32dbc6 przekazuje queue+20 jako trzeci argument metody +88. Nie trzeba zwiększać
tolerancji ani dopasowywać kwaternionu po błędzie. Przesunięcie offsetu struktury
nie jest różnicą wartości payloadu. Drugi sender dodaje referencje w packet+8
oraz +80, zachowując ten sam world/scale. Spany transformacji packet+60..78
pozostają puste: ta droga publikacji nie jest syntetycznym wariantem wielu instancji.

Implementacja w istniejących instance_owners.cpp i engine_250.hpp:
- drugi hook 3dbbdc i jego prolog 20 B; sprawdzenie obu callsites 3286f4/bfc9d9;
- sygnatura sześciu argumentów, z piątym wskaźnikiem i szóstym bool na stosie;
  wszystkie trafiają do oryginału dokładnie raz, bez zmiany. Caller używa stanu
  nonvolatile; obserwujemy cały sender z wywołaniem wirtualnym kolejki, bez
  detoura konstruktora ani niskiego helpera matematycznego;
- oba sendery wywołują ObserveWorldPublication -> RecordWorldPublication przed
  oryginałem. To zapobiega wyścigowi odbioru z dopiero późniejszą rejestracją;
- wspólne kontrole parent binding/source rig/child-local/native Compose,
  rzeczywistego world komponentu i unit scale. Nierozpoznany binding zachowuje
  status4/3/5 zamiast uzyskiwać potwierdzenie przez sam wybór sendera;
- ten sam ledger i dokładne position/quaternion/scale, proxy/generacja/component/
  epoch, kontrola niejednoznaczności, frozen append i istniejący pełny dowód GPU;
- referencje skinningu pozostają własnością silnika/kolejki. Nasz writer nie
  dostaje wskaźników do dodatkowych zasobów. Budżety, anulowanie i retire bez zmian;
- pięć hooków zakładanych/odpinanych wspólnie; niepełne założenie odłącza zestaw.

Nie zmieniono tolerancji, kontroli QS, masek/włosów ani shaderów. API7 i JSON25
bez zmian, ponieważ transport/source world nie zmienia kontraktu. Wydanie:
0.23.3 / cvdc.21, mask6, owner1, build ABI2. Próba runtime ma potwierdzić numery
publikacji ORAZ odbioru, source world status1 i GPU status1 dla nakładki. Samo
zniknięcie status6 nie wystarcza: kolejne braki bindingu/Compose muszą pozostać jawne.

Weryfikacja wydania: Debug oraz Release poprawne. Siedem prologów i sześć
bezpośrednich callsites zgodne z lokalnym PE; ten sam zestaw pięciu hooków
w attach/rollback/detach. Nie hookujemy konstruktora ani Compose. ZIP ma sześć
plików zgodnych bajtowo z Release oraz manifest cvdc.21/API7.
Rozmiar 699170 B; SHA256 4d9cfd54be9166889c8b3f5e7520041f185f3999b88de3888575f97c39e72505.
Usunięto poprzednią paczkę 0.23.2; staging CPack zawiera tylko 0.23.3.
Nie instalowano DLL do gry ani nie wykonano próby F8; wymagane kolejne capture.


## Poprawki review: okna i faktyczne przyjęcie — 0.23.4 / cvdc.22

Review wykazał dwa problemy: wynik starego odbioru mógł być zapisany po zmianie
okna oraz ledger zawierał próby publikacji, które kolejka mogła pominąć.
W 32c058 ścieżka 32c1eb -> 32c500 zwraca true bez rezerwacji wpisu. Pierwszy
problem wymaga zamrożenia kontekstu, drugi dowodu konkretnego przyjęcia, a nie
interpretacji bool ani zmiany tolerancji.

Implementacja pozostaje w istniejących plikach. Sender obu wariantów tworzy
wyłącznie prywatną, zagnieżdżalną kopię TLS WorldPublication. Przywołuje wszystkie
argumenty oryginału dokładnie raz. Źródło, parent binding, local, Compose, world
komponentu, rig i unit scale są sprawdzane przed skopiowaniem próby. Referencje
skinningu nadal należą do silnika, a writer ich nie otrzymuje.

Nowy hook obejmuje cały handler 32c058 (bool(this,packet)), bez patchowania
atomowej instrukcji ani leaf helperów. Oryginał wykonuje się dokładnie raz,
bez naszego mutexu. Kopiujemy przed nim: generację, właściciela, payload,
nagłówek aktywnego bufora (lane +267ba4, count +267ba0, pointer/capacity pod
+267b80 + lane*16), engine/host frame. Po powrocie oba nagłówki i frame muszą
być zgodne, licznik nie może cofnąć się, a zakres obserwacji jest ograniczony.
Nie ograniczamy po cichu liczby NPC ani rozmiaru bufora silnika do budżetu hosta.

Spośród nowych indeksów wymagamy dokładnie jednego wpisu 128 B dla tego proxy,
z identycznym world/scale, bounds (6 float, bez padding), obiema referencjami,
flagą i pustym zakresem wielu instancji. Slot przechowuje world pod +20,
bounds +50, referencje +8/+10, flagę +68, count +7c. Inne równoległe proxy nie
mogą dostarczyć pasującego wpisu. Nakładanie wywołań dla TEGO SAMEGO proxy
unieważnia identyfikację obu operacji; nie wybieramy najbliższego indeksu ani
ostatniego licznika. Skipped/odrzucony/niejednoznaczny request nie tworzy dowodu.

Ledger jest mapą konkretnych slotów. Znany receiver z return 32dbcc wskazuje
slot przez descriptor-20h. Zamraża jego kopię przed wywołaniem oryginału,
sprawdzając epoch/proxy/generację komponentu i cały payload. Znacznik consumed
zapobiega ponownemu użyciu dowodu; przy nowym zapisie slot jest unieważniany
przed publikacją nowego potwierdzenia. Guard native 32dd84 i 26117fc sprawdza
protokół zerowania uchwytu proxy po odbiorze; nie hookujemy tych helperów.
Nie ma globalnego wyszukiwania równych payloadów i dobierania późniejszych prób.

Generacja world jest osobna od watch_epoch palety. Rośnie w ClearWorldEvidence,
również przy wymianie skinning_sources w tym samym watch_epoch. Odbiór i handler
kolejki kopiują ją na wejściu, kontrolują przed dopasowaniem i po oryginale.
Callback starej generacji nie zapisuje wyniku ani nie dekrementuje stanu nowej.
Aktywne callbacki handlera ORAZ odbioru są liczone przez krótki RAII scope, także przy unwind;
po reset nie przyjmujemy dowodów, dopóki stare wywołania nie wyjdą naturalnie.
Nie czekamy na nie aktywnie i nie zatrzymujemy silnika. Jest to także ochrona
przed nieobserwowanym requestem sprzed włączenia nowego okna.

Nakładające się odbiory/handler kolejki dla proxy mają status13
(overlapping_world_queue_operations). Starszy kończący się callback nie może
nadpisać nowszego wyniku. Właściciel jest sprawdzany ponownie po oryginale.
Mapy i ich konserwatywny koszt node/bucket mieszczą się w CPU64 MiB; overflow
odrzuca capture. Rekordy ze znacznikiem consumed pozostają rozliczone do reset,
a ponowne użycie tego samego klucza nie jest naliczane jako kolejna alokacja.
Zachowujemy pełne kontrole palety/QS/GPU, frozen append, retire i limity GPU.

### Ponowny review

Przeanalizowano ścieżki: true bez alokacji; false przy braku miejsca w kolejce;
nowy wpis; cudze równoległe proxy; dwa równoległe wywołania tego samego proxy;
zmianę lane/nagłówka/frame; reset przed/po zamrożeniu odbioru; zmianę rejestracji
źródeł bez nowego watch_epoch; ponowne użycie slotu; spóźniony stary callback;
wyczerpanie budżetu. Przy niejednoznaczności brak proof, bez fallbacku lub
zwiększania tolerancji. Podczas review dodano osobną generację world oraz
naturalne drenowanie callbacków, żeby objąć reset skinning_sources i callbacki
rozpoczęte przed włączeniem obserwacji. Sprawdzono rozmiary/offsety struktur,
argumenty 4/6/2/3 oraz ten sam zestaw sześciu hooków attach/rollback/detach.

Guardy PE obejmują nowy handler, rezerwację atomic xadd, branch skip, wywołania
obu senderów przez slot80, receiver slot88, cleanup/swap i wcześniejsze prologi.
Nie dodano assemblera, narzędzi ani plików testowych. API7/JSON25 pozostają
zgodne; publication_sequence identyfikuje teraz potwierdzone przyjęcie (zgodnie
z intencją kontraktu), bez eksportu adresów wpisów. Wydanie 0.23.4/cvdc.22.
Nie wykonano próby w grze; statyczny review nie zastępuje runtime F8.

Weryfikacja wydania: finalne Debug i Release zbudowane poprawnie. 16 guardów
prologów/protokołu porównano z lokalnym EXE; sześć hooków ma identyczny zestaw
attach/rollback/detach. Kod maszynowy Release zachowuje caller return address
przy wejściu do receivera oraz bool oryginału przez destructor scope; queue
handler ma dwa argumenty. Ponowny statyczny review zamknął wskazane P1/P2,
z ochroną resetu źródeł i obu rodzajów aktywnych callbacków. Nie jest to
potwierdzenie braku błędów runtime ani zakończenie walidacji szkieletu.
ZIP: 703171 B, sześć plików identycznych z Release, manifest
cvdc.22/API7. SHA256 1d6d347462eb6eac1966771d3bded9e58724da6c1a6312f7a41efe49452c813a.
Usunięto poprzedni ZIP 0.23.3; CPack staging zawiera tylko bieżące wydanie.
Nie instalowano paczki do gry i nie wykonano F8.


## Runtime attachment i obie aktualizacje world — 0.24.0 / cvdc.23

Dwa capture 0.23.4 z 2026-11-14 01:49: 203/203 dokładnych dowodów palety GPU
oraz world siatki, ale 203/203 world status4. Publikacja i odbiór istniały,
source world było null. Stare dane nie pozwalają przypisać callera każdej próbki.

Rozpoznanie lokalnego PE 2.5:
- 329460 wywołuje resolver attachmentu (slot d8) i 329890. Druga funkcja składa
  wynik z local +c0, zapisuje world +e0 i publikuje przez slot240 PRZED 32a844.
  Stara obserwacja ograniczona do ChildWorld/TLS propagatora tego nie obejmowała.
- parentTransform +90 jest definicją entITransformBinding, nie runtime
  attachmentem. Porównanie jej uchwytu z runtime obiektem tablicy dzieci było błędne.

Usunięto hook propagatora; obserwowane są całe 329890 i 93a638. Przygotowanie
odbywa się wyłącznie dla encji obserwowanych NPC. Native 405ab8/4056c8 wybiera
ITransformAttachment w przychodzącej części tablicy attachments +70, do uint16
+80; pełny count +7c i capacity +78 są sprawdzane przed i po odczycie. Wymagany
jest jeden wpis attachmentu tożsamego z faktycznym wywołaniem, zgodny destination +40 i ważne weak
kontrolery. RTTI rozpoznaje łańcuch rodziców +10 do typu z globalnego 3bc2ec0.
GetType dekodujemy jako leaf mov rax,[rip+disp32]; ret, bez wywołania obcego kodu.
Konstruktor 202fcc kopiuje weak source +30/+38 oraz destination +40/+48.
HardAttachment 3614618 / resolver 32b100 kopiuje source world +e0/+f0.
SlotAttachment 3030580 / 329a20 używa indeksu +58 i 32a4d4; jego równy wynik
nie dowodzi direct bindingu. Slot (21) i nieznany layout (22) są niedostępne.

Dowód tożsamości nie opiera się na podobieństwie world. Windows x64
RtlCaptureContext/RtlVirtualUnwind odtwarzają audytowany caller i nieulotne
rejestry, bez zmiany stosu, breakpointów i hooka wspólnego resolvera:
- 32a97d -> 93a638: attachment [RBP-30], source RDI, child [RBP-40], output RBP-20;
- 3296cd -> 329890: rekord 40 B w RDI: child +0, source +10, attachment +18,
  output RBP-20;
- 402a13 i 29b2fdd: attachment RDI, child RBX, source [RSI], output RSP+30;
- 92fc4a: attachment RBX, child RDI, source [RSI], output RSP+30;
- 246bdd2: attachment [RBP-30], source [RBP-40], child RBX, output RBP-20.
Te wskaźniki muszą zgadzać się z konkretnym attachmentem i argumentem update.
Unwind ma limit 24 ramek, granice stosu, monotoniczny RSP i osłonę SEH.
Niepowodzenie daje 47, różne binding/source 48, różne child/output 49.
329555 przekazuje root world bez resolvera: status46, bez zgadywania bindingu.
2456f8c konstruuje jawny world: status14/path8. Inni callerzy: status14.
Callsites, prologi, sloty resolverów i native helpery są kontrolowane z PE.
Callerzy obu całych update nie wymagają dodatkowych volatile rejestrów po call;
leaf constructor, Compose i resolver pozostają bez hooków.

Przed update kopiujemy przypięty source/rig, source world i child-local.
Czyste Compose działa na własnych kopiach. Podczas synchronicznego sendera
ponownie kontrolujemy attachment/listę, source/rig, wynik update, payload world
i unit scale. Dalej obowiązuje dowód NOWEGO wpisu kolejki, odbioru, append,
pełnej zgodności GPU world/palety i QS, grafu/markerów/fence. Bez aktywnego capture
update przechodzi wprost do oryginału. Generacja/pasywne wygaszanie obejmują
teraz update i oba sendery, nie tylko queue/receiver. Nie zmieniamy gry własnym
mutexem wokół oryginalnego update ani nie odczytujemy późniejszego world wstecz.

API skinningu 8 dodaje update_path/binding_kind do rg_skinning_world. JSON26
zachowuje te pola i szczegółowe statusy 14..49: caller/kontekst, brak attachmentu,
odczyt/weak, destination/source/rig, slot/layout, resolver, quaternion, Compose,
wynik native/publikacja, local/attachment/source zmienione, unit scale,
epoch/generacja oraz dokładne niedopasowania sender->queue. Nowy kod nie emituje
ogólnego status4. observation_status nadal zachowuje powód pierwotnego odbioru.
Budżety sizeof obejmują większy dowód; limity CPU/GPU i overflow są bez zmian.
Maski, włosy, shadery, obrazy i synchronizacja po DLSS nie zostały zmienione.

Kompilacja i review nie potwierdzają runtime wszystkich bindingów ani zgodności
z temporalną rekonstrukcją DLSS. Wymagana jest próba w grze z ruchem, czapką i głową.

Review 0.24.0: wiele różnych attachmentów nie powoduje odrzucenia. Tożsamość
pochodzi z faktycznego callera, a nie z kolejności lub wartości world. Wymagany
jest jeden zgodny wpis tego konkretnego attachmentu; jego duplikaty dają 43.
Podczas publikacji ponownie sprawdzane są również source component ID i rig path.


Weryfikacja wydania 0.24.0: kompilacja Debug i Release przez Visual Studio/MSBuild
zakończona poprawnie. Ponowny ręczny review objął dobór faktycznego attachmentu,
weak/source/rig, callsites i rejestry nieulotne, granice/niepowodzenie unwind,
TLS przy zagnieżdżeniu, anulowanie/generacje, brak mutexu wokół update silnika,
transport do końcowego JSON oraz niezmienione bramki GPU/nakładki.
Sprawdzono 17 zestawów bajtów PE, 7 bezpośrednich callsites obu update i dwa
sloty resolverów vtable. Ten sam zestaw sześciu hooków jest zakładany,
wycofywany przy niepowodzeniu i odpinany; stary hook propagatora usunięto.
ZIP zawiera sześć dozwolonych plików, bajtowo równych drzewu Release;
manifest cvdc.23/API8. Rozmiar 706535 B; SHA256
27d728247943100f8c8f070be1857a8a7e0b440891a31385aedeecc5dff97bcb.
Usunięto poprzedni ZIP 0.23.4; CPack staging zawiera wyłącznie 0.24.0.
Nie instalowano do gry, nie przeprowadzono próby F8 ani runtime unwind.


## Flagi attachmentu, dowód wybranego drawu i diagnostyka — 0.24.1 / cvdc.24

Cztery capture 0.24.0 z 2026-11-14 03:01:43/52/58 i 03:02:03: 155/155 dokładnych
palet GPU i world siatek, lecz 155/155 world status44, wszystkie path3/direct.
Nie wystąpiło ponawianie GPU. Runtime potwierdził odczyt audytowanego callera,
attachmentu i referencji source/destination; dalsze kontrole były niewykonywane.
Nie mamy zapisanej wartości flag 0.24.0, więc sam status44 nie rozróżnia bitów.

Filtr attachment+50 (bit3 wymagany, bit1 wykluczony) pochodzi z 403fd4,
budującego cache rekurencyjnej propagacji. Nie jest uniwersalnym testem aktywności
attachmentu. 329460 wywołuje resolver z konkretnego rekordu kolejki bez takiego
veta. 32b100 dla rozpoznanego HardAttachment kopiuje source world i zwraca true.
AA044c ustawia bit1 po 4056c8, AA0558 go kasuje; nie nazywamy bitów globalnym
aktywne/nieaktywne. Nowe dopuszczenie opiera się na rzeczywistym wywołaniu
resolvera i niezmienionych kontrolach callsite/attachment/source/child/output,
RTTI/weak, źródła/rigu, pełnego world/Compose/local, unit scale i transportu GPU.
Nie emituje status44, ale zachowuje bajt flag i sprawdza jego niezmienność w
AttachmentStable. Nie obsługuje przez to slotów, nieznanych layoutów ani root
update bez resolvera. Brak obserwacji flag zapisuje null, a nie domyślne zero.

Review wykazał osobną lukę: PaletteEvidence zatrzymywało world pierwszej próby,
mimo późniejszego nagrania kopii pod innym evidence_draw_id. Teraz po pierwszej
udanej REJESTRACJI kopii zamrażamy certyfikat z append tego konkretnego drawu.
Nie zmieniamy pierwszej, niezmiennej historii CPU ani początkowego world siatki.
Nadal wymagane są fence/marker/graf, wszystkie bajty GPU palety/world i QS.
Po nagraniu kopii nie ma następnej próby w celu ukrycia niezgodności.
API sprawdza również zgodność world.evidence_draw_id z właściwym drawem kopii;
niezgodność ma status50. Pierwszy odrzucony certyfikat nie znika: każda próba
GPU zapisuje własny world_status, observation_status, path/kind, flagi oraz
numery publikacji/odbioru. Ewentualny konflikt poprawnych certyfikatów source
world i pełnych source/local transformów pozostaje trwały. Brak certyfikatu
z innego drawu nie jest porównywany jako puste źródło i nie nadpisuje dowodu
faktycznie nagranej kopii. Nie wybieramy world po najmniejszym błędzie ani QPC.

API skinningu 9 rozszerza rg_skinning_world i rg_skinning_attempt. Wszelkie
kopie i rejestry nadal wliczają sizeof do CPU 64 MiB; GPU budżet/retire bez zmian.
JSON27 zastępuje niejednoznaczne incomplete trzema oddzielnymi informacjami:
- sample_collection_incomplete: dotychczasowa niepełność zbierania próbek;
- exported_samples_world_verification: no_exported_samples / incomplete /
  all_exported_samples_verified (wyłącznie zakres eksportowanych próbek);
- skeleton_output_status: unavailable / available_for_confirmed_bones_only.
Nie są to deklaracje pełnych szkieletów, wszystkich materiałów ani temporalnego
GT DLSS. Źródłowe RGB/depth/maski, włosy/shadery i tolerancje bez zmian.

Nie dodano nowych hooków ani zależności. Sama kompilacja nie potwierdza runtime
kontroli, które wcześniej były blokowane przez status44. Wymagana próba F8.


Weryfikacja 0.24.1: kompilacje Debug i Release zakończone poprawnie.
Ponowny ręczny review objął: źródło reguły flag vs rzeczywiste wywołanie,
niezmienione kontrole identity/rig/Compose/GPU i tolerancje, wybór certyfikatu
append przy nagraniu kopii, brak podmiany historii CPU/world siatki, trwałość
konfliktów i pierwotnych przyczyn, brak ponowień po nagraniu, przekazanie nowych
pól przez API9 do JSON27 oraz sizeof/budżety i retire przy anulowaniu.
Nie dodano testów ani nowych hooków. ZIP ma sześć dozwolonych plików, identycznych
bajtowo z Release, poprawny CRC i manifest cvdc.24/API9. Rozmiar 708520 B.
SHA256 be08bf545b50453d7cba269d039ba630daaf3ae1520a4015081549c7cefeec60.
Nie instalowano do gry i nie wykonywano F8 na 0.24.1; runtime po usunięciu
błędnej bramki flag nadal wymaga sprawdzenia w grze.


## Zakres odczytów skinningu — kolektor 0.24.2 / host cvdc.24 bez zmian

W capture 0.24.1 z 2026-11-15 16:20:15 czterech widocznych NPC miało 10/10
poprawnych eksportowanych próbek CPU/GPU/world. Główna scena zawierała też
9 zakresów draw dla NPC 1088,1099,1110,1143,1157, poza obserwowanym zbiorem
widocznych ID. UpdateSkin celowo ich nie odczytywał, ale OnOwnedDraw pytał o
skinning_snapshot i jego RG_E_UNAVAILABLE ustawiał globalną flagę niepełności.

Obecnie WatchNpcSkinning publikuje pod g_instanceMutex posortowany zbiór
żądanych ID i rzeczywisty wynik rejestracji hosta. OnOwnedDraw sprawdza zakres
przed zapytaniem do hosta. Range spoza zbioru nadal pozostaje w diagnostyce
właścicieli i maskach, lecz nie powoduje błędu skinningu. Braki wewnątrz zbioru,
nieudana rejestracja, konflikty world i limity pamięci nadal oznaczają niepełność.
Zbiór zachowujemy przez final rearm i zmiany frustum; nie jest kopiowany z późniejszej
maski. Stop/anulowanie zeruje zakres. Wynik klatki posiada własne ID i licznik,
więc zwolnienie przypięć nie zmienia zapisywanego JSON. Bajty ID są liczone w
budżecie kolektora. Cancellation cleanup po rejestracji przeniesiono poza mutex
callbacku, ponieważ StopNpcSkinning także go blokuje; nie ma rekurencyjnego locku.

JSON28 dodaje sample_collection_scope, sample_collection_npc_ids,
watch_registration_result i skipped_out_of_scope_ranges. Nie zmieniono źródeł
REDGraph, manifestu hosta, API9, masek, shaderów, source world, QS ani tolerancji.
Regułę jakości klatek z pominiętymi postaciami/ciałami zapisano w specyfikacji
i AGENTS. Aktualne ustalenie przypisuje kwalifikację do datasetu aplikacji Python;
mod zachowuje kontrole techniczne i zapisuje materiał źródłowy z jawnymi brakami.
Detekcja pominiętych obiektów i kwalifikacja offline nie są częścią tej poprawki.


Weryfikacja 0.24.2: Debug i Release skompilowane przez Visual Studio/MSBuild.
Ręczny review objął zgodność zakresu z argumentami rejestracji, zachowanie go
przez rearm i reset klatki, brak zapytań spoza zbioru, zachowanie błędów rejestracji
oraz odczytów wewnątrz zbioru, stop/anulowanie, brak rekurencyjnego locku i własne
kopie ID w writerze. Nie dodano testów ani hooków. ZIP: sześć plików, poprawny CRC,
identyczność z Release. DLL i manifest REDGraph są bajtowo identyczne z 0.24.1.
Rozmiar 711328 B; SHA256 f44c477561635ee8f95ecda296af3b24bfebd3c6f5b765b3f972968398fb71c4.
Nie uruchamiano gry i nie wykonywano próby F8 na 0.24.2. Docelowa kwalifikacja
klatek z pominiętymi postaciami należy do przyszłej aplikacji Python; mod odpowiada
za poprawność techniczną przechwycenia, a zapis nie jest akceptacją do datasetu.


## 0.25.0 — kamera GPU i wejście DLSS

Host 0.6.0+cvdc.25, camera API 1, JSON29. Pola host/build-info dopisane na końcu;
pozostałe API i tolerancje bez zmian. Kolektor wymaga dokładnego buildu/API.

engine_blocks.cpp zachowuje BufferRef zapisu cb12 oraz pasywnie obserwuje
publiczne eksporty Streamline. Podpięcie przy BaseInitialization i symetryczny
detach obejmują SetConstants, SetTag i EvaluateFeature. Callsite SetConstants
7eecb8 w engine_250.hpp zweryfikowano w lokalnym EXE 2.5. Nie hookujemy nowego
leafa silnika i nie blokujemy oryginałów mutexem. Stałe/tagi są zamrażane przed
Evaluate, a dopasowanie obejmuje token, viewport, frame/view, listę poleceń,
rzeczywiste zasoby i extenty. Obserwacja jest ograniczona do wybranej klatki;
nie nadpisują jej następne rendery podczas oczekiwania na GPU.

Kontrakt publicznego x64 Constants: BaseStructure 32 B, projekcja +32,
odwrotna +96, jitter +352, position +376, osie +388/+400/+412,
near/far/FOV/aspect +424. Kontrolujemy GUID i wersje 1/2. Resource, ResourceTag
oraz ViewportHandle mają oddzielne GUID/wersję 1. FrameToken jest wyłącznie
kluczem tożsamości podczas wywołań; nie wywołujemy jego metod ani nie eksportujemy
adresu. Źródła ABI: https://github.com/NVIDIA-RTX/Streamline/tree/main/include
(sl_struct.h, sl_consts.h, sl_core_types.h, sl_core_api.h), bez aktualizacji SDK.
SR feature=0, RR=1001; FG nie stanowi potwierdzenia upscalingu.

instance_mask.cpp kopiuje 40 wierszy przez rzeczywisty deskryptor VS b1,
rozwiązany ze znanej graphics root table/mapy CBV. Wymaga pełnego viewportu,
znanego heap i zatwierdzonego grafu. Prywatny UAV/readback ma marker frame/draw;
snapshot sprawdza fence. Po dispatch odtwarzamy graphics root, heaps, tabele
oraz PSO. Zasoby/pipeline idą przez retire. Dwa committed buffers to 128 KiB,
uwzględnione w kosztach maski. Nagrana kopia bez readback/markera odrzuca capture.

Ponownie zdeasemblowano 2369 VS z obu przypiętych cache gry. 1650 miało
bezpośredni łańcuch b1 rows 28..31 do czterech SV_Position. Dalsze prześledzenie
xyz do odejmowania integer origin z row 38 i konwersji /131072 pozostawiło
1048 wariantów. Kwalifikacja sprawdza faktyczny handle cb1, wspólne xyz oraz
łańcuch fmul/fmad/fadd do StoreOutput, zamiast nazwy materiału/obecności rejestru.
Posortowany katalog HASH i SHA256 kanonicznych hash+LF są w manifeście;
źródła cache są wspólne z skinning_shader_audit. Bez dystrybucji bytecode/deasemblacji.

render_collector.cpp porównuje pełną projekcję danych GPU/CPU z rzeczywistym
origin, dla trzech głębokości i różnych x/y. Budżet wynika z float epsilon
oraz kondycjonowania obliczenia, nie z dopasowania w pikselach. Weryfikuje
też Streamline i jitter (clip +2*jx/w, -2*jy/h), bez szukania innego znaku.
Dopiero pełny łańcuch dopuszcza projekcję Streamline bez jittera do post-DLSS.
Braki pozostają w metadanych, bez fałszywej flagi verified.

camera_check jest na RGB po DLSS. pose_check korzysta z nowej projekcji po jej
potwierdzeniu. Depth/maska pozostają odwzorowaniem natywnym, a temporalnej
zgodności każdego piksela DLSS nie deklarujemy. Zmiana nie implementuje Pythona.

Dodatkowo tą samą kontrolą prześledzono pozostałe 2019 VS z obu cache:
453 warianty statycznej/innej geometrii spełniły pełny kontrakt projekcji i origin.
Końcowy katalog ma 1501 hashy (1048 ze zbioru skinningu + 453 pozostałe).
Dowód kamery nie wymaga ID właściciela/NPC: UNKNOWN_OWNER jest dopuszczony
wyłącznie dla odczytu kamery z audytowanego draw. Inne flagi, zerowy draw,
nieznany viewport/binding i brak dowodu grafu pozostają blokadą. Nie zmienia to
kwalifikacji właścicieli ani filtrów maski. Pozwala to uzyskać certyfikat również
w kadrze bez NPC, jeśli użyto rozpoznanego VS sceny.

Weryfikacja wydania 0.25.0: Debug i Release zbudowane MSVC 19.51 / CMake / Ninja.
Review objął zgodność publicznego ABI i callsite, odtwarzanie stanu graphics,
marker/fence, retire zasobów i pipeline, okno wybranej klatki, stałe/tagi sprzed
Evaluate, zmianę wersji podczas wywołania, tożsamość listy/zasobów, zerowe drawy,
nieznanych właścicieli i brak NPC oraz brak promowania niezweryfikowanej projekcji.
Jednorazowo skompilowano rzeczywistą funkcję CameraJson i sparsowano jej wynik
ścisłym parserem JSON dla trzech stanów, null/NaN/Inf i znaków specjalnych.
Nie dodano stałych testów ani narzędzi. ZIP ma sześć plików, poprawny CRC,
manifest i DLL bajtowo zgodne z Release. Pliki audytu i kontroli eksportera
usunięto; pozostaje jeden ZIP 0.25.0. Nie uruchamiano gry i nie wykonano F8;
przejście certyfikatów oraz nakładki po DLSS wymagają próby użytkownika.
ZIP: 739720 B; SHA256 971ef4592e9e0acc71025442946423498c915a83aad84096d8ed43044be76099.


## 0.25.1 — historyczne podejście, zastąpione po review przez 0.25.2 — geometry depth i wejście ModifyDepth do DLSS

Host cvdc.26 / camera API 2 / JSON30. Nowa funkcja camera_depth_snapshot jest
na końcu tabeli; wcześniejsze funkcje i układy wejściowe pozostają. Nie zmieniono
mask API 6, skinning API 9, owner API 1 ani tolerancji. Kolektor wymaga zgodnego
hosta. Nowe identyfikatory/callsite i PS hash są w engine_250.hpp.

Przyczyną 3/3 blokad 0.25.0 było porównanie różnych depth: zapis 61f178d4,
DLSS debf0c27. Native 77e537 deklaruje debf0c27; 77f26d pobiera jego TextureRef,
77f2e3 przekazuje do managera 228f210, tag przy 228f47b (internal 3 -> public
BufferTypeDepth=0 przez 2290540) trafia do SetTag 2e818d9. Evaluate callsite
228f815/return 228f81b jest teraz kontrolowany. Publiczne ABI nie wymaga nowego
hooka silnika. Katalog node_shaders.csv upstream ma stare hashe: rzeczywisty
cache 2.5 ma WeaponDepthCorrection e8544afe49d22533c310e38b5da3c9cc.

Audyt tego PS: jedyny Texture2D<float> t0, punktowy Load, depth<0.9f wraca
bez zmiany; drugi wariant rekonstruuje głębię, m.in. przez cb1/cb12, i zapisuje
SV_Depth. Nie ma podstaw do nazywania ModifiedDepth kopią identyczną bitowo.
Granica float32(0.9) pochodzi z porównania w shaderze. Nie poszerzamy tolerancji.
Deasemblacji i shaderów gry nie dystrybuujemy.

engine_blocks zamraża tagi i przed Evaluate uruchamia private depth readback.
instance_mask kopiuje płaszczyznę 0 realnego zasobu z tagu. render_flow udostępnia
wewnętrzne flush_pending_for_list: sprawdza listę z TLS i materializuje już
kolejkowane bariery tą samą funkcją co flow_transition. Dopiero potem wymagamy
zaobserwowanego NPSR na tej samej liście/epoch. CopyTextureRegion -> readback,
własny marker frame, dokładne przywrócenie pierwotnych flag. Żadne root/PSO/heaps
nie są zmieniane. Alokacje są ograniczone budżetem i idą przez retire razem
z przypiętym źródłem. Kolejne Evaluate oznacza niejednoznaczność.

frame_readback zachowuje oddzielną referencję do ModifiedDepth z tego samego
pre callback/view/frame. Po fence camera_depth_snapshot sprawdza źródło/rozmiar,
marker oraz cały payload: bit-exact float32, bez epsilon. Każda różnica przy
native<0.9f blokuje potwierdzenie. Pozostałe różnice wymagają obserwacji znanego
PS ModifyDepth w zatwierdzonym grafie. Zapisujemy liczniki także dla odrzuceń.
Reason: 1=brak znanego binding/state, 2=format/rozmiar, 3=budżet, 4=alokacja/mapa
przy nagrywaniu, 5=Map po fence, 6=marker, 8=wiele Evaluate, 9=nieznana lista/TLS.
Brak certyfikatu nie promuje kamery; błąd nagranej kopii odrzuca przechwycenie.

Nie zmieniamy resource_match_mask na 7. Osobny dlss_depth_correspondence opisuje
związek źródeł, nie identyczność skorygowanych pikseli. Nowe pole nie deklaruje
pełnego odtworzenia korekcji broni ani temporalnej segmentacji DLSS. Wartości
skorygowanej głębi są obserwacją gry, a ich kwalifikacja należy do Pythona.
Null/nieobsługiwany tag unieważnia starszy zasób, a walidator zeruje wcześniejsze
flagi przy ponownym sprawdzeniu. Stary stały napis binding=unverified w logu
zastąpiono wynikiem rzeczywistej kontroli.

Weryfikacja 0.25.1: Debug i Release zbudowane MSVC 19.51 / CMake / Ninja.
Review objął natywny łańcuch tagu/evaluate, rzeczywisty PS ModifyDepth i jego
próg, stan płaszczyzny 0, flush kolejkowanych barier na tej samej liście,
przywrócenie pełnych flag, marker/fence, retire, budżet i wiele Evaluate.
Dodatkowo: zerowanie starych flag, unieważnienie null/nieobsługiwanych tagów
oraz nieudanego SetTag/SetConstants zamiast zachowania wcześniejszego dowodu.
Jednorazowo skompilowano rzeczywisty walidator i eksport CameraJson, podając
zapisane GPU/cb12/SL macierze z trzech ujęć 0.25.0 i modelowy ukończony dowód
głębi. Wszystkie trzy przeszły dalsze kontrole; celowo błędny piksel spoza
zakresu korekcji blokował wynik i usuwał wcześniejsze verified. JSON sparsowany
ściśle. Nie jest to weryfikacja nowej kopii GPU w grze. Pliki robocze usunięto;
nie dodano stałych testów/narzędzi. ZIP ma sześć plików, poprawny CRC oraz DLL
bajtowo zgodne z Release. Nie wykonywano F8 na nowej wersji.
ZIP: 744445 B; SHA256 d1063634994ee4e6c8df49ae9ebc9dc5f20441041f2fcff45100d0c28c0a1530.

## 0.25.2 — poprawki po review kamery i głębi

Host cvdc.27 / camera API 3 / JSON31. Zastępuje regułę dopuszczania różnic
z 0.25.1: sam PS ModifyDepth i native>=0.9 nie dowodzą obliczonej korekcji.
Każda różnica blokuje gpu_link_verified; correction_verified=false. Obserwacja
konkretnego drawu wiąże audytowany PS z rzeczywistym DSV (obserwowane utworzenie/
kopiowanie deskryptora), frame/view i zatwierdzonym węzłem grafu. JSON zapisuje
producer_draw_id oraz zgodność targetu z tagowanym depth. Nie jest to jeszcze
dowód odczytu t0/CBV ani pełnego odtworzenia skorygowanego payloadu. Te braki są
jawne; nie podnosimy tolerancji i nie promujemy ich do certyfikatu.

ResourceLifecycle: OnlyValidNow=0 jest kopiowany przed oryginalnym SetTag.
Kopia i referencja COM powstają w okresie ważności zasobu; przy Evaluate używamy
wyłącznie tożsamości, nigdy dereferencji tego tagu. UntilPresent=1 i
UntilEvaluate=2 są kopiowane przed Evaluate, zgodnie z kontraktem. Tag 2 jest
unieważniany po wywołaniu, także przy błędzie. Nieobsługiwane lifecycle i łańcuchy
next (w tym PrecisionInfo), duplikaty istotnych tagów oraz ephemeral RGB nie
mogą potwierdzać późniejszego obrazu. Znany stan płaszczyzny 0 może być jeszcze
DEPTH_WRITE: po flush barier kopiujemy i dokładnie przywracamy stan, bez zgadywania
przyszłego NPSR. Same root/PSO/heaps nie są zmieniane.

Snapshot ma tag_accepted i evaluation_linked, własny marker/fence oraz budżet
wyrównanych alokacji. Wielokrotne Evaluate unieważnia certyfikat zamiast wyboru
wygodnego wyniku. Błąd markera/Map nagranej kopii odrzuca capture także wtedy,
gdy źródło jest niejednoznaczne. Bufory i zasoby zwalniamy przez retire.

Weryfikacja macierzy kamery jest niezależna: GPU VS b1/cb12, token/lista/view,
RGB, extenty, pozycja, osie, odwrotna projekcja i jitter nadal muszą przejść
kontrole. Dopiero wtedy nakładka korzysta z zaobserwowanej projekcji bez jittera.
Brak certyfikatu zgodności depth pozostaje osobnym wynikiem i nie udaje błędu
macierzy. Nie oznacza to potwierdzenia każdego piksela temporalnego DLSS.
API 3 dopisuje pola do rg_camera_depth, zachowując prefiks i zapis ograniczony
struct_size klienta. Tabela rg_host bez zmiany, pozostałe API i tolerancje bez zmian.

Odbiór w grze: jedna paczka z oboma DLL; dwa podobne ujęcia z wspólną sceną,
ruch NPC/kamery i porównanie schowanej/wyciągniętej broni. Oceniać osobno
camera.verification_status oraz dlss_depth_correspondence: status/reason,
tag_lifecycle, snapshot_timing (1=SetTag,2=Evaluate), tag_accepted,
evaluation_linked, producer_target_matches, liczniki różnic i gpu_link_verified.
Brak pełnego dowodu korekcji jest oczekiwanym jawnym ograniczeniem, nie zgodą
na przyjmowanie nieudowodnionych wartości.

Weryfikacja 0.25.2: końcowy Debug i Release przeszły MSVC 19.51 / Ninja / CMake.
Ponowny review objął lifecycle, wygasanie tagów i wiele Evaluate, zachowanie
markera/fence również przy niejednoznacznym źródle, limity, retire i zgodność
prefiksu API. Jednorazowo skompilowano bieżące funkcje VerifyCaptureCameras
i CameraJson na macierzach trzech zapisanych ujęć 0.25.0, z modelowym wynikiem
odczytu depth: dokładna zgodność, różnica depth, brak depth, błędny extent oraz
niepotwierdzone Evaluate. Wszystkie kontrole przeszły, JSON sparsowany ściśle.
To nie jest próba nowych hooków/odczytu GPU w grze. Nie dodano stałych testów.
ZIP: sześć plików, CRC poprawne, zawartość bajtowo zgodna z Release i manifestem.
Rozmiar 745877 B, SHA256 7ea81ce1f8f8b947efb898d76fa9e21e98387f8e847f3beec0df455c7c7c7d1f.

## 0.26.0 — pełny audyt producenta depth i wejścia DLSS

Host cvdc.28 / camera API 4 / JSON32. Zakres zastępuje zakaz wszelkich różnic
z 0.25.2: dopuszczenie wymaga teraz pełnego dowodu obliczeń oryginalnego producenta,
a nie wyjątku dla zakresu >=0.9. Kamera pozostaje oceniana niezależnie.

Rozpoznane luki 0.25.2: mask_submission_nodes zbierało wyłącznie RenderElements,
więc ModifyDepth zawsze odpadał w g_allowedNodes; observer dodatkowo odrzucał
RG_DRAW_SYSTEM i zależał od drogi NPC. Historia stanów miała tylko osiem wpisów
na wątek, resetowała się przy arm/rearm i ClearState. reason=1 obejmował kilka
warunków, więc stare logi nie wskazują jednoznacznie, który zatrzymał konkretną
kopię. Nie przedstawiamy każdego z tych problemów jako potwierdzonej przyczyny
każdego starego capture. Nowa wersja usuwa te luki i rozdziela powody odrzucenia.

Implementacja w istniejących plikach:
- graph_probe.cpp dopuszcza jednoznaczne ModifyDepth na tym samym zweryfikowanym
  łańcuchu submission typu 1 między clear i copy.
- passes.cpp wywołuje osobny observer rzeczywistego fullscreen drawu przed
  callbackami klientów, bez zależności od mapowania NPC.
- instance_mask.cpp przechowuje ciągłą historię list/generacji, przypina tożsamość
  COM i nie gubi stanu przy przekazaniu listy innemu workerowi. Reset zaczyna
  nową generację; ClearState zachowuje stany zasobów i aktywne zapytania.
  Rejestr jest ograniczony do 256 list, 1024 zasobów/listę, 64 podzasobów/zasób
  oraz 131072 wpisów stanów globalnie. Utracona historia staje się nieznana;
  przepełnienie w aktywnym capture odrzuca próbę.
- Hooki CreateSRV, CreateCBV, CreateUAV i obu CopyDescriptors śledzą t0, w tym
  unieważnienie deskryptora nadpisanego innym typem. Nie dekodujemy uchwytów.
  Tożsamość pochodzi z rzeczywiście związanej shader-visible heap i jej
  obserwowanej zawartości, a rejestry z bieżącej definicji root silnika 2.5.
- Audytowane hashe: PS e8544afe49d22533c310e38b5da3c9cc,
  VS ebc6c7bdf5bebf6cefabffb9feab42d9 (SV_VertexID, fullscreen triangle,
  brak zasobów VS). PS czyta tylko t0 oraz b0/b1/b6/b12, zapisuje SV_Depth,
  bez UAV/discard. Identyfikatory i rejestry są w engine_250.hpp/UPSTREAM.json.
  Bytecode gry ani deasemblacje nie są dołączane do repo/wydania.
- Observer wymaga direct command list, tożsamości root z rzeczywistym PSO,
  znanych tables/heaps, pełnych viewport/scissor, poprawnego typu SRV/DSV,
  odrębnych zasobów wejścia/wyjścia, depth ALWAYS/write ALL, braku koloru,
  stencil, predykacji i aktywnych/nieznanych queries. Dopuszcza wyłącznie 3x1,
  w tym RG_DRAW_SYSTEM. Cull state musi przepuszczać audytowany fullscreen VS.
- Bezpośrednio po oryginalnym draw powstają kopie GPU wejścia i wyniku.
  Oryginalne VS/PS oraz wiązania rysują do prywatnego DSV w tym samym formacie;
  powstaje osobny readback replay. Przebieg jest niezależny od poprzedniej
  zawartości docelowej głębi (pełny draw ALWAYS bez stencil/discard/predykacji).
  Nie zmieniamy shadera na stałą etykietę i nie odtwarzamy arytmetyki CPU.
- Projektowy CS kopiuje b0/b1/b6/b12 (33/54/7/157 float4, z uwzględnieniem
  wyrównania b1) wraz z markerem frame/audit draw. Wszystkie alokacje i setup
  kończą się przed pierwszą zmianą stanu listy. OM, PSO, graphics root, heaps
  i wszystkie znane tables są przywracane; cache silnika jest unieważniany.
- Trzy kopie obrazów mają osobne markery frame/draw/kind. Po fence odczytujemy
  wszystkie, również gdy inna część audytu jest niedostępna. Błąd Map/markera
  nagranej kopii odrzuca całe przechwycenie. Wiele drawów jest niejednoznaczne.
  Committed allocations są liczone z wyrównaniem w budżecie GPU 512 MiB,
  a źródła, heaps, pipeline i bufory zachowują retire także po anulowaniu.

Warunek correction_verified:
1. Wejściowy SRV to zapisany geometry depth i wszystkie jego piksele są równe.
2. Cały wynik oryginalnego draw jest bitowo równy replay oryginalnych shaderów.
3. Wynik DSV jest zasobem rzeczywiście otagowanym dla DLSS i ma identyczny payload.
4. Markery/fence, stałe, jednoznaczność oraz SetTag/Evaluate/frame/view/token/
   viewport/lista przechodzą kontrole. Nie stosujemy epsilon, fitowania ani
   odstępstwa dla samego zakresu broni.

API 4 dopisuje pola rg_camera_depth oraz camera_depth_audit_snapshot i
camera_depth_pixels na końcu tabeli. Starszy camera_depth_snapshot zachowuje
prefiks i respektuje struct_size. Collector wymaga dokładnego buildu hosta.
producer_draw_id jest lokalnym numerem audytu, a nie ID drawu właścicieli NPC.

Po poprawnym readback zapisujemy pre_dlss/dlss_input_depth.dds jako R32_FLOAT,
w wewnętrznej rozdzielczości. Plik jest w tym samym atomowym zapisie i budżecie
dysku; jawna lista RemovePending obejmuje go także po awarii. JSON zapisuje
jego dostępność, źródło, format i pitch; brak to null. Nie podmieniamy istniejących
depth.dds ani masek. Surowe geometry depth broni/rąk ma szczególne kodowanie:
nie należy używać go jako zwykłej głębi sceny przy unprojekcji. Rzeczywiste wejście
DLSS nie jest obrazem po upscalingu, temporalną mapą głębi ani automatycznie
metryczną odległością. Dokładności każdego piksela RGB po DLSS nadal nie deklarujemy.

Rozdzielone reason odczytu SL: 11=brak listy/zasobu, 12=brak generacji,
13=niezaobserwowany zasób, 14=nieznana płaszczyzna, 15=nieobsługiwana lista,
16=COMMON bez dowodu; 9 pozostaje brakiem kontekstu/flush.
Producer reason jest nazwanym enum rg_depth_audit_reason: 100 brak drawu,
101 niejednoznaczność, 102..113 kontrola grafu/drawu/PSO/stanu/wiązań/setup,
119 wyjątek CPU, 120 limit trackera, 121..129 Map/markery, 130 rozmiar,
131 Map tagu, 132 wejście geometryczne, 133 replay, 134 wynik/tag,
135 brak potwierdzenia tagu/evaluate. Powody i wszystkie liczniki są w JSON/logu.

Odbiór tej wersji wymaga jednej paczki i F8: schowana broń, nóż, pistolet,
karabin, ruch kamery/NPC. Dla korekcji oczekujemy producer_status=2,
correction_verified=true, constants_verified=true oraz pełnej liczby pikseli
przy zerowych producer_input_differences/replay_differences/producer_tag_differences.
Different_pixels native-vs-DLSS może być dodatnie: musi wynikać z potwierdzonego
producenta. Osobno sprawdzamy obraz nowego DDS i dotychczasowy pose_check po DLSS.
Nie uznajemy tego wyniku za osiągnięty na podstawie samej kompilacji.

Uzupełnienia review 0.26.0: certyfikat wymaga także zgodności GPU cb12
ze składowymi rzeczywiście czytanymi przez PS: rows 21..24.xyz i 27.zw.
Porównanie jest bitowe; shared_camera_different_words zachowuje różnice całego
bloku, a shared_camera_used_word_mismatches obejmuje używane składowe. Zmiana
nieużywanej ekspozycji/paddingu nie udaje zmiany kamery. GPU b6 musi mieć
scale=(1,1), offset=(0,0) i clamp zachowujący indeksy pikseli. Obie kontrole
są wymagane do correction_verified; osobne pola ujawniają wynik.

Audyt wymaga zgodności obserwowanego root, PSO, natywnego root urządzenia
(+0x1410638) i cache kontekstu (+0x3d8). RestoreState 2fa5278 i jego callees
3e3be8/3e3c18 sprawdzono w lokalnym EXE 2.5: odtwarzają oba root signatures
oraz heaps; potem odtwarzamy wszystkie znane graphics tables i oryginalny PSO.
Subskrypcje oryginalnego drawu są zamrażane przed działaniem observerów,
aby zmiana/inwalidacja ich cache nie usuwała zdarzenia dla innych klientów.
Nowe offsety są w engine_250.hpp; historycznych nazw plików nie zmieniono.

Pełny scissor może być większy od viewportu, ale musi obejmować cały obraz.
SRV MipLevels=UINT_MAX jest dopuszczony wyłącznie przy rzeczywiście jednej mipie.
Scalar t0 wymaga mapowania pierwszego kanału na memory component 0. Read-only
stencil w oryginalnym DSV nie zmienia przebiegu bez stencil; prywatny DSV ma
flags NONE, a oryginalny jest odtwarzany bez zmian.

Producer reason 136 oznacza różne używane składowe kamery, 137 inne adresowanie
pikseli. Powody 140..166 rozdzielają szczegółowo brak generacji, stan OM/root/
heaps/viewport/scissor/predication/query, natywny root/cache, poszczególne t0 i
b0/b1/b6/b12, DSV/SRV oraz nieznany/niewłaściwy stan wejścia i wyjścia. Ich
nazwy są enumem w rg_host.h; nie wracamy do zbiorczego reason=1.

Zachowanie ClearState i predykacji sprawdzono z dokumentacją Microsoft:
[ClearState](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-clearstate),
[predication](https://learn.microsoft.com/en-us/windows/win32/direct3d12/predication).
Sloty COM sprawdzono programowo z vtable używanego Windows SDK 10.0.26100.0:
Device CBV=17/SRV=18/UAV=19/DSV=21/Sampler=22/Copy=23/Simple=24;
GraphicsCommandList Reset=10/Clear=11/Viewport=21/Scissor=22/Barrier=26/
BeginQuery=52/EndQuery=53/Predication=55. Sampler pozostaje nietknięty.

Review i kontrole 0.26.0:
- Uzupełniono weryfikację natywnego root/cache i zachowanie subskrypcji innych
  klientów. Audytowany VS używa tylko SV_VertexID, więc nie odrzucamy PSO
  wyłącznie za istnienie nieużywanego input layout.
- Zachowano ClearState/query lifetime, rozdzielono EndQuery timestamp od innych
  queries, kontrolę predykacji, limity, generacje i powody stanów źródła/celu.
- Jednorazowo skompilowano aktualne funkcje odczytu audytu i śledzenia stanów
  z modelowymi buforami/odpowiedziami Map oraz atrapami COM/native callbacks.
  Przeszło 38 kontroli: pełny poprawny łańcuch, różnice każdego odcinka,
  kamery/adresowania pikseli, uszkodzone markery, błędy Map, brak fence,
  niejednoznaczność, nieudany tag/evaluate, starszy prefiks API i limity,
  >8 list, przekazanie listy workerowi, query/timestamp, Reset/ClearState,
  przejścia płaszczyzn, split/aliasing i historia sprzed arm.
- Na macierzach sześciu rzeczywistych ujęć 0.25.2 z bronią skompilowano bieżący
  VerifyCaptureCameras i CameraJson. Przeszło 36 scenariuszy (6x6): dokładna
  głębia, różnica bez dowodu, pełny modelowy dowód korekcji, niepoprawne wartości,
  brak odczytu i błędny extent. JSON sześciu kamer oraz dostępnego/brakującego
  dodatkowego obrazu sparsowano ściśle, bez NaN/Infinity.
- Oba lokalne cache shaderów mają rozmiary i SHA256 zgodne z przypiętym
  manifeście audytu. Sloty vtable oraz kod natywnego RestoreState sprawdzono
  niezależnie. Zastosowane kontrole nie oznaczają wykonania nowych hooków,
  replay i kopii GPU w działającej grze. Runtime wymaga odbioru tej paczki.
- Nie dodano stałych testów ani narzędzi; pliki robocze są usuwane po kontroli.

Wydanie 0.26.0: końcowy Debug i Release zbudowane MSVC 19.51 / CMake / Ninja,
w tym projektowy CS audytu przez DXC Windows SDK 10.0.26100.0. ZIP zawiera
sześć plików, CRC poprawne; DLL i licencje są bajtowo zgodne z Release,
manifest ze źródłowym UPSTREAM.json. Nie zawiera ustawień użytkownika, PDB,
logów, shaderów gry ani narzędzi roboczych. Rozmiar 760992 B.
SHA256: 728e7ad7369f71c97fc125cb6f0b406f01c5b75542cf1560261ff14ff2e7ccd8. Nowej próby F8 w grze nie wykonano.


## 0.26.1 — czas życia rejestru list i log odrzucenia

Host cvdc.29; camera API 4 i JSON32 pozostają bez zmian. Nowe wartości enum
167..170 rozszerzają powody błędów bez zmiany układu struktur i funkcji API.
Kontrole zgodności, tolerancje, shadery oraz limity pozostają zachowane.

Dwie próby F8 2026-11-16 o 12:17:58 i 12:18:18 na 0.26.0 zakończyły się
ogólnym komunikatem o replay/readback. Próby nie opublikowały plików. Log nie
zachował producer_reason ani audit_readback_failed, więc historycznej gałęzi
odrzucenia nie można jednoznacznie odtworzyć z tych danych.

Rozpoznany defekt w instance_mask.cpp: tablica 256 wpisów przypinała każdą
napotkaną listę COM do końca sesji. Brak zwalniania wpisów powodował trwałe
wyczerpanie rejestru po obrocie 256 obiektów, niezależnie od liczby żywych list.
Jednorazowa próba rzeczywistych list D3D12/WARP odtworzyła problem przed zmianą:
256 ukończonych cykli, 256 zatrzymanych wpisów, registry_full=1.

Naprawa stosuje istniejący w hoście wzorzec sprawdzania własnego pina COM:
przed arm i przed odmową rejestracji zwalnia wpisy bez zewnętrznych właścicieli.
Końcowy Release odbywa się poza mutexem. Nie dodaje hooka Release, nie usuwa
historii żywych list, nie zwiększa limitu. Dokładnie 256 poprawnie śledzonych
list jest dopuszczone; nieudana rejestracja 257. powoduje błąd. Pierwszy błąd
pozostaje w danej próbie także po późniejszym zwolnieniu miejsca. Powody:
167=list_registry_full, 168=list_resource_limit, 169=global_state_limit,
170=state_allocation_failed. Następne arm rozpoczyna osobną ocenę.

frame_readback.cpp buduje opis błędu przed anulowaniem/zwolnieniem snapshotu:
frame, completed_fence, api_result, snapshot_status/reason z nazwą,
producer_status/reason z nazwą, draw/draws, recording_generation,
audit_readback_failed, constants_verified, tag_accepted i evaluation_linked.
Osobno raportuje etap producer replay, tagged readback/pixels lub błąd kontraktu
API. Odrzucenie kamery zawiera frame/fence/status/failure_reason/draw.
capture.cpp dopisuje request oraz fazę preliminary_visibility/final_capture/file_write.
Błędy nadal odrzucają całą próbę; nie publikujemy diagnostycznego złego capture.

Jednorazowa próba finalnego rejestru na D3D12/WARP przeszła: 600 kolejnych
cykli tworzenia/zamykania/zwalniania, odzyskanie nieużywanych wpisów, zachowanie
historii dokładnie 256 żywych list, odrzucenie 257., trwały błąd w próbie oraz
nowa generacja bez odziedziczonej historii. Rzeczywiste funkcje formatowania
sprawdzono dla 14 powodów krytycznych producenta i błędu markera snapshotu;
opis pozostaje po wyzerowaniu źródłowej struktury. Niezależny review wychwycił
i poprawił błędne uznanie samego zapełnienia 256 wpisów za przepełnienie;
ponowny review nie zgłosił kolejnych konkretnych problemów.

Te kontrole potwierdzają defekt i naprawę rejestru oraz trwałość informacji
w logu. Nie dowodzą, że właśnie rejestr zablokował historyczne próby, ani nie
zastępują odbioru replay/GPU w grze. Po instalacji obu DLL odbiór obejmuje kilka
F8, także po dłuższej rozgrywce, bez broni i z bronią oraz przy ruchu kamery/NPC.
Ocenę zgodności depth/kamery wykonujemy z plików i szczegółowego logu tej wersji.

Wydanie 0.26.1: Debug i Release zbudowano MSVC 19.51 / CMake / Ninja.
Pozostały wcześniejsze ostrzeżenia vendor o std::filesystem::u8path; nowe pliki
nie zgłosiły ostrzeżeń. ZIP ma dokładnie sześć dozwolonych plików; CRC jest
poprawne, zawartość identyczna bajtowo z Release, manifest zgodny ze źródłem.
Rozmiar 763530 B; SHA256 b742c0fbbdd42fa4976acf5875a59cdfdd03f30186bd3b297563d24c1e1fbc44.
Nie wykonano nowej próby F8 w grze. Pliki jednorazowych kontroli i poprzedni ZIP
0.26.0 usunięto po sprawdzeniu nowej paczki.


## 0.26.2 — domknięcie dwóch luk audytu z review

Host cvdc.30; publiczne camera API 4 i JSON32 pozostają zgodne strukturalnie.
Nie zmieniono shaderów, tolerancji, limitów ani kryteriów zgodności.

- instance_mask.cpp: 65. odrębny podzasób podczas przechwycenia ustawia pierwszy
  trwały błąd 171=subresource_limit przed utratą historii. Następna bariera nie
  usuwa błędu. Poza oknem capture historia pozostaje nieznana, bez certyfikatu.
  Wartość enum dodano w rg_host.h, a nazwę błędu w frame_readback.cpp.
- engine_blocks.cpp / instance_mask.cpp/.hpp: akceptacja SetTag jest oddzielona
  od potwierdzenia Evaluate. Begin unieważnia wcześniejszy depth link i nadaje
  wewnętrzny token. Finish zatwierdza go dopiero po powrocie oryginału i kontroli
  frame/view/token/viewport, jednej ewaluacji oraz niezmienności stałych i tagów.
  Wiązanie listy/zasobu i akceptacja tagu nadal są wymagane. Drugi Evaluate,
  błąd oryginału, zmiana obserwacji, anulowanie i stary token nie potwierdzają
  depth. Serial przetrwa rearm; token i licznik prób są zerowane przy retire.
  Oryginał jest wywoływany bez mutexów; commit jest poza g_slMutex. Dla lifecycle 0
  nie odczytujemy ponownie wygasłego tagu, a lifecycle 2 wygasa także przy błędzie.

Przed poprawką jednorazowy odczyt rzeczywistych funkcji wykazał brak błędu dla
65. podzasobu i sześć nieprawidłowych dodatnich statusów w scenariuszach Evaluate.
Po zmianie kontrola granicy obejmuje 64 wpisy, powtórzony wpis, przepełnienie,
odbudowę stanu bez usunięcia błędu, księgowanie i utratę historii poza capture.
Dwanaście scenariuszy Evaluate przeszło z modelowanymi odpowiedziami natywnymi:
poprawna pojedyncza ewaluacja, duplikat, zmiana tagów/stałych, zagnieżdżenie,
błąd, anulowanie, zmiana klatki, lifecycle 0/2, brak certyfikatu podczas oryginału
oraz spóźnione zakończenie sprzed rearm. Weryfikowano bieżący kod funkcji,
bez dodawania stałego zestawu testów. Nie jest to próba GPU/Streamline w grze.

Ponowny niezależny review nie znalazł blokujących błędów w obu poprawkach;
sprawdzono także duplikaty/zagnieżdżenia, tokeny sprzed rearm, lifecycle i kolejność
mutexów. Debug i Release zbudowano MSVC 19.51 / CMake / Ninja; pozostały znane
ostrzeżenia vendor std::filesystem::u8path. ZIP ma sześć dozwolonych plików,
poprawne CRC i zawartość identyczną bajtowo z Release oraz źródłowym manifestem.
Rozmiar 763802 B; SHA256 e5c95f51629a89bbf427be7e3d59eed9cdf2e338a52c133353675815f485c038.
Nie wykonano próby w grze. Jednorazowe pliki kontrolne i ZIP 0.26.1 usunięto
po weryfikacji nowej paczki.


## Rozpoznanie po próbie 0.26.2 — stany pierwszego użycia tekstur (2026-11-16)

Zakres: analiza lokalnego EXE 2.5 i zaproponowana poprawka; bez implementacji
ani nowej paczki. Oba ukończone ujęcia 13:10:00 / 13:10:22 mają reason=13
(brak zasobu w historii listy DLSS) i producer_reason=163 (brak stanu wejścia
ModifyDepth). Nie doszło do replay/porównania; nie są to różnice głębi.

Potwierdzony kodem EXE mechanizm, pominięty w dotychczasowym rejestrze:
- TransitionTexture 337264 wywołuje 337380 na trackerze kontekstu +538.
  Nowy wpis otrzymuje sentinel stanu 80000000. Ścieżka pierwszego użycia
  3375DB -> 337C78 zapisuje wymagany stan w mapie tracker+70 (=kontekst+5A8)
  i aktualny stan lokalny w wpisie, bez wywołania kolejkującego barierę 3377D0.
  Warianty per-subresource mają analogiczną odroczoną tablicę tracker+D0.
- FlushPendingBarriers 3E3BB4 czyta wyłącznie kontekst+528/+534 i wywołuje
  COM ResourceBarrier przez vtable+D0 (slot 26). Nie rozlicza mapy +5A8.
  To wyklucza założenie, że sam flush musi uzupełnić nasze Binding.states.
- Rozliczanie pierwszych użyć: 3E66DC -> 337F20, wspólny rejestr stanów
  urządzenia +1AE39C8 oraz osobny kontekst przygotowywany do barier.
  3E7B5C iteruje konteksty; 22EF830 wywołuje ten etap przy składaniu pracy.
  Ścieżka 3E6CFC scala wymagania dwóch zestawów kontekstów. To nie jest
  bezpieczna podstawa do łączenia historii według kolejności callbacków CPU.
- ModifyDepth Execute 7F476C pobiera geometry 61F178D4 i modified DEBF0C27.
  Graf z bieżącej sesji potwierdza oba żądania w PostGBufferOverrides/m5.
- ApplyDLSS Execute 77E4C8 pobiera DEBF0C27. Wrapper tagu 2E8175C wywołuje
  slSetTag w 2E818D9, potem TransitionTexture w 2E818F0. Dla wejściowego
  tagu depth (caller 228F404, type=0, read flag=1) przekazuje stan C0.
  Ta konkretna ścieżka jest dowodem wyboru przez silnik, nie przyzwoleniem
  na wpisywanie stałego C0 do moda ani zgadywanie stanu innych wariantów.

Przyczyna luki: Binding.states jest historią jawnych barier tylko jednej
listy/generacji. Nie zawiera znanego silnikowi stanu lokalnego pierwszego
użycia, rozliczanego później. Powiększenie rejestru, usuwanie starych pinów
ani ponowny flush nie dodają tej brakującej drogi. Logi historycznych klatek
nie przechowują tabel natywnych ani prologów: sam mechanizm jest potwierdzony
statycznie; certyfikat jego wykonania dla konkretnego capture trzeba zebrać.

Proponowany zakres wykonawczy (do zatwierdzenia):
1. engine_250.hpp: zweryfikowane punkty i layout dla tej wersji gry.
   render_flow.cpp/.hpp: odczyt aktualnego lokalnego stanu i pierwszego użycia
   z tożsamością TextureRef/COM, kontekstu/listy/generacji i płaszczyzny.
   Nie używać późniejszego globalnego stanu ani sentinel jako COMMON.
2. Obserwować rozliczenie pierwszego użycia i powiązać z rzeczywistą pracą
   przygotowaną przed daną listą. Wymaga dowodu przejścia albo zweryfikowanego
   braku potrzeby zmiany stanu, z kontrolą tej samej tożsamości i generacji.
   Nie przenosić stanu z dowolnej innej listy według czasu CPU.
3. instance_mask.cpp: kopie wykorzystują zaobserwowany stan lokalny, zachowują
   dokładne flagi i oryginalny stan po kopii. Dowód jest oczekujący do kontroli
   rozliczenia/submission oraz dotychczasowych markerów/fence. Brak wymaganego
   dowodu nie może tworzyć correction_verified. Ujawnić pochodzenie i wynik
   dowodu w API/metadanych z zachowaniem starego prefiksu i wersjonowaniem.
   Zachować wszystkie porównania obrazów, replay, kamery i Evaluate.
   Nowa droga dotyczy potwierdzonego pierwszego użycia. Nie może być ogólnym
   fallbackiem po overflow, split/aliasing ani utracie historii. Takie wcześniejsze
   odrzucenia pozostają obowiązujące, dopóki nie ma osobnego pełnego dowodu;
   sam aktualny wpis natywny nie kasuje przyczyny nieznanego stanu.

Odbiór musi wykazać realne kopie i pełne liczniki porównań dla obu tekstur,
nie tylko brak reason=13/163. Zweryfikować również no-op pierwszego użycia,
oddzielną listę barier, Reset/ponowne użycie kontekstu i jawny brak dowodu.
Bez runtime nie deklarujemy potwierdzonego correction_verified ani domknięcia
tego etapu. W tej analizie nie zmieniono kodu ani przechwyceń użytkownika.


## 0.27.0 / cvdc.31 — first-use i bezpieczny odczyt shaderem

Powyższy zakres analizy został zaakceptowany. Implementacja zastępuje pomysł
bezpośrednich barier COPY_SOURCE na oryginalnych teksturach odczytu: podczas
review wykazano, że scalanie kontekstów może poszerzyć wymagania flag odczytu
już po nagraniu body. Powrót do węższego local state byłby wtedy niepoprawny,
a późniejsze odrzucenie dowodu nie cofnęłoby błędnej komendy GPU. Użytkownik
osobno zaakceptował własny shader bez zmiany stanu źródła.

Pliki: istniejące engine_250.hpp, render_flow.cpp i internal.hpp (nie istnieje
osobny render_flow.hpp), instance_mask.cpp/.hpp, rg_host.h, wspólny CMake oraz
frame_readback.cpp/capture.cpp kolektora. Własny HLSL pozostaje osadzony w pliku
instance_mask.cpp; CMake generuje wyłącznie robocze nagłówki VS/PS w build.
Host cvdc.31, camera API5, JSON33; stare pole rg_host oraz prefiks rg_camera_depth
pozostają zgodne. Wrapper audit respektuje struct_size starszego klienta.

Odczyt native map: nagłówek 32 B, węzeł 20 B (next/hash/key/StateRange),
kontrola powtarzanego nagłówka i wpisu, ograniczone przejście łańcucha. Tablice
subresource mają ptr/uint32 capacity/uint32 used (A1FDA8), nie 16-bitowy used.
Zapis first/count w StateRange pozostaje 16-bitowy. Brak, sentinel lub niezgodna
lokalna wymagana domena nie tworzą stanu. Aktualne TextureRef wskazuje tę samą
przypiętą teksturę COM. Przed i po resolverze sprawdzamy także COM bieżącego
kontekstu, aby pooling kontekstów nie przywiązał nowej listy do starego pinu.

337F20 obserwujemy w trzech zweryfikowanych callerach: 3E679D, 3E70AB i C3F1BE.
Whole-sender 3E6CFC / caller 22EFB73 zachowuje kontekst scalania przez TLS.
Callery sprawdzono także pod kątem żywych rejestrów volatile; oryginały wywołujemy
bez naszych mutexów. Rezerwacja odcinka przed oryginałem pozwala obserwować
rzeczywistą barierę z resolvera; brak potrzeby przejścia wynika z odczytanego
stanu, nie z braku callbacka. Transfer bez własnego first-use wymaga dokładnej
kotwicy jawnej historii prefixu. Sam lokalny wpis albo dowolny równy payload
innej listy nie wystarczy. Ścieżki zoptymalizowane bez wymaganego świadka pozostają
niepotwierdzone; nie zastępujemy ich stanem zgadywanym.

Queue ExecuteCommandLists slot10 zamraża generacje przed oryginałem i po nim
zapisuje rzeczywiste uporządkowanie na tej samej kolejce direct. Nakładanie,
duplikat, odwrotna kolejność, reset i stary epoch blokują certyfikat. Licznik
aktywnych wywołań obejmuje także okres poza arm, aby rearm nie ukrywał starej
pracy. Claim i każdy odcinek wchodzą do istniejącego budżetu 131072 wpisów;
8 slotów / 256 odcinków jest ograniczeniem pamięci, nigdy zgodą na skrócenie.
Przepełnienie ma reason172 i odrzuca capture. Anulowanie zwalnia wpisy i oddaje
COM do retire poza mutexem. Brak rozliczenia zachowuje status pending/unavailable,
nie potwierdza correction_verified.

Własny PS Load/asuint używa prywatnego RTV R32_UINT i SRV źródła float; oryginalna
tekstura nie dostaje barier. Dopuszczalne PSR/read unions pochodzą z obserwacji.
Target ModifyDepth nadal wymaga dokładnego DEPTH_WRITE. Odtwarzamy graphics
root/tables, compute tables, heaps, PSO, OM, viewport/scissor i topology. Compute
root/constants/root descriptors nie są zmieniane przez ten przebieg. Zmiana
heaps unieważnia obie domeny tabel, dlatego compute ma osobną obserwację29/31.
SetPipelineState1 slot75 unieważnia wiedzę o graphics PSO. Slots i QI wersji4
zweryfikowano w używanym Windows SDK; starsze/interfejsy o innej tożsamości nie
uruchamiają własnego przebiegu. Natywny GSroot zawiera wyłącznie tables:
1.0: 108c7e0 -> 108cb24 -> 108cba4; 1.1: 2fa4ddc -> 2faa154 -> 2faa020.
Oba creatory zapisują device+1410638; helpers wpisują pełny parametr32B type0.
Nie przenosimy tego założenia na dowolny root innego moda lub innej wersji gry.

API/JSON zachowuje trzy state_proofs, nazwane reason, źródło i anchor, local/
first/resolved state, generację i submission_verified. Odczyt jest oddzielony
od certyfikatu; source_read_shader_recorded nie oznacza zgodności. Pełne
porównania wszystkich pikseli input/replay/tag, GPU CBV, markerów, fence,
kamery i Evaluate pozostają bez zmian. Sam zgodny obraz nie omija dowodu.

Weryfikacja przed wydaniem:
- Rzeczywiste funkcje depthReadPipeline/prepareDepthRead/recordDepthRead i shader
  uruchomiono na D3D12 WARP z włączoną warstwą debug. R32_FLOAT 19x11,
  R32_TYPELESS 1485x835 i R32G8X24_TYPELESS 19x11 przeszły pełne porównania bitów,
  także 0/-0, denormal, największy skończony float i dane zmienne przestrzennie.
  Kolejny draw i dispatch bez ponownego wiązania potwierdziły odtworzenie GS/CS,
  także oryginalnego celu/scissor. Brak błędów ERROR/CORRUPTION debug layer.
- Jednorazowe fixture rzeczywistych stateMap/rangeState/stateCovers,
  verifyStatePath/stateExecuteLists/native_state_barriers sprawdziły kolizje,
  cykl, układ/liczniki, sentinel, read unions, brak bariery, split/aliasing,
  kolejność w jednej i kilku paczkach, duplikat, overlap, Reset i limit list.
  COM pochodził z WARP; zdarzenia silnika i wywołanie kolejki były modelowane.
  Nie jest to wykonanie resolvera gry ani dowód całego łańcucha runtime.
- Rzeczywisty wrapper API przeszedł canary starego prefiksu i odrzucenie zbyt
  małego struct_size. Eksport CameraJson sparsowano ściśle, sprawdzając nowe
  role/reason/ID, boolean i null dla niefinitywnej liczby.
- Dwa niezależne review nie znalazły nowych blokujących błędów po poprawkach
  COM/generacji i odtwarzania compute tables. Dodatkowy audyt GSroot potwierdzono
  lokalnym EXE. Próby są jednorazowe i nie tworzą stałego frameworka testów.

Odbiór gry pozostaje do wykonania po instalacji paczki: wymagamy realnego
state_proofs_verified oraz pełnych liczników porównań, osobno zgodnej kamery.
Nie deklarujemy jeszcze correction_verified dla żadnego nowego ujęcia gry.


Wydanie 0.27.0: Debug i Release zbudowane MSVC 19.51 / CMake / Ninja.
Pozostały wyłącznie istniejące ostrzeżenia vendor u8path; nowe porównanie enum
nie generuje już ostrzeżenia signed/unsigned. ZIP ma sześć dozwolonych plików,
poprawne CRC, oba DLL identyczne z Release i manifest identyczny ze źródłem.
Rozmiar 778405 B; SHA256
6b7fd484914536b7ee38c3c268e70350e661b7d7339208408d08ec62876d51e2.
Po walidacji usunięto jednorazowe pliki kontrolne, staging CPack i zastąpiony
ZIP0.26.2. Zachowano dane użytkownika oraz niezwiązane katalogi build.


## Rozpoznanie po trzech ujęciach 0.27.0 — 2026-11-16, bez nowego buildu

Materiały: capture 14:49:14 / 14:49:20 / 14:49:27, frame126950 /127290 /127557,
logi obu DLL z sesji14:38:07. Wszystkie JSON33 kompletne, kamera GPU/Streamline
potwierdzona; source_read_shader_recorded=false, state_proofs wszystkie wyzerowane,
producer_reason163, snapshot reason13, zero porównań i brak dlss_input_depth.dds.
Nie jest to różnica pikseli ani odrzucenie markera nagranej kopii.

Co da się dokładnie wywnioskować z zapisu:
- Odmowa następuje w captureTextureState przed native_texture_state. Ta druga
  zeruje wynik i ustawia reason1 natychmiast przy wejściu; taki reason nie występuje.
- g_bindingFailure wyklucza końcowy odczyt: audit_readback_failed=false i brak
  szczegółowego reason błędu rejestru. Pozostają stateHistoryInvalidated lub
  istniejący wpis zasobu bez znanego stanu plane0/all. Kod zwraca false przed
  zapisaniem rozróżnienia i dlatego żadnego z tych dwóch warunków NIE WOLNO
  przedstawiać jako indywidualnie zaobserwowanej wartości dla historycznych ujęć.
  Proces gry nie był już uruchomiony podczas analizy; stan RAM nie jest dostępny.

Potwierdzone problemy konstrukcji / dalsze blokady (kod + lokalny EXE2.5):
1. instance_mask.cpp barriers: dowolny ALIASING kasuje WSZYSTKIE states listy
   i ustawia stateHistoryInvalidated aż do Reset. Dotyczy także bariery bufora
   lub innej tekstury. captureTextureState i recorded_texture_state nie dopuszczają
   wtedy drogi native/anchor. native_state_barriers także odrzuca dowód przy
   dowolnym aliasingu w prefixie bez sprawdzania zasobu/etapu. Nie jest to precyzyjna
   kontrola żywotności przechwytywanej tekstury.
2. SRenderFlow HandleRequest334A34 w fazie2 obsługuje zdarzenie początku życia
   tekstury przez334B51->3E3540 (bufor:334B58->3E8C04). 3E3540 tworzy rzeczywistą
   barierę ALIASING (3E35A3 type1, Before+E8, After+F0), kolejkuje3377D0 i woła
   3E380C z konkretnym TextureRef. 3E380C po aliasingu tworzy/odnajduje lokalny
   StateRange (3E3830), pod blokadą czyta globalny wpis (3E3854) i przepisuje go
   do LOCAL current map (3E386A..3E38B1). Brak globalnego wpisu ma w samym silniku
   gałąź zerowania3E3865, lecz mod NIE może zgadywać tej wartości bez świadectwa
   rzeczywistego wykonania i kontroli tożsamości. Ten mechanizm nie tworzy mapy
   first-use. Następny TransitionTexture może być no-op, zatem nie będzie COM
   bariery przejścia ani first-use. native_texture_state wymaga obu current
   i first-use map, więc odrzuci tak prawidłowo zasianą teksturę reason2.
   Trzeba zebrać pełny dowód samego aliasowania/zasiania i późniejszego zużycia;
   samo usunięcie stateHistoryInvalidated byłoby niepoprawne i niewystarczające.
3. captureTextureState blokuje native także gdy states.contains(resource), nawet
   jeżeli obserwacja dotyczy wyłącznie innej płaszczyzny (np. stencil plane1).
   Należy odróżnić brak wiedzy o plane0 od split/utraconej historii plane0;
   nie akceptować tego przez usunięcie blokady dla wszystkich istniejących wpisów.
4. stateResolve odrzuca prefix==effective jako reason19. Rozliczenie 337F20
   jest jednak legalnie in-place:3E709A..3E70A6 przekazuje target=ctx oraz
   destination=source=ctx+538. Po wcześniejszym transferze dowodu na taki prefix
   obecny kod odrzuci zakotwiczenie na tej samej liście. Nie wolno zastąpić tego
   self-edge w DAG ani dopuścić prefixIndex==bodyIndex; kotwiczenie stanu w ramach
   istniejącego nagrania i relacja prefix->body są różnymi rodzajami dowodu.
5. Brak first/global map i nieobsługiwany resolver są łączone w zbyt ogólne
   przyczyny. Brakuje także jawnego wyniku wczesnej kontroli historii oraz detalu
   depthReadBindings/prepareDepthRead. reason_name=none przy nieuruchomionej
   próbie nie wyjaśnia braku dowodu. W następnej uzgodnionej implementacji każdy
   warunek musi zachowywać własny reason i informację, czy został wykonany.

Sprawdzono także dalszy przebieg: source format19 jest obsługiwany przez prywatny
shader (próba WARP z poprzedniego etapu), extenty1485x835 są zgodne, lifecycle1,
jednoznaczny Evaluate i jego lista/token/viewport przechodzą istniejący niezależny
certyfikat kamery. Producer draw jest jeden, znany shader i wcześniej sprawdzane
root/DSV/SRV/viewport/scissor przechodzą do kontroli stanu. Nie ma dowodu overflow.
Po blokadzie stanu nie wykonano kontroli depthReadBindings/pełnego setupu/replay,
rozliczenia nowych claimów i pełnych porównań; ich runtime wyniku NIE da się
odtworzyć z tych capture. Nie deklarujemy, że wszystkie dalsze warunki przejdą.

Wniosek: problemem jest niepełny model pochodzenia stanu/lifetime, nie shader
kopiujący ani potrzeba większych tolerancji. Zakres następnej poprawki wymaga
obsługi konkretnych epok aliasingu i natywnego zasiania, rozdzielenia plane0,
zakotwiczenia in-place oraz szczegółów wszystkich bramek. Zachować overflow,
split, null/wildcard aliasing bez dowodu, kontrolę COM/generacji, submission,
markery/fence i wszystkie porównania. Nie zmieniono kodu ani nie wykonano buildu.


## 0.28.0 / cvdc.32 — implementacja poprawnej drogi alias/reseed

Uzgodnione poprawki wykonano w istniejących plikach, bez nowego frameworka.
API6 dopisuje cztery pola diagnostyczne na końcu rg_camera_depth; JSON34.
Zachowano prefiksy API4/API5, pozostałe ABI i przypiętą bazę upstream/SDK.

Dowód pochodzenia aliasu:
- Whole sendery3E3540(texture) /3E8C04(buffer), sig void(bool,u32 after,u32 before),
  oraz faktyczne reseed3E380C(global,local,id), return3E35F9. Callery/rejestry
  volatile sprawdzono w lokalnym EXE2.5; nie powtarzamy wcześniejszego błędu R10.
- Texture ledger powstaje przy wejściu do reseed, już po append3377D0. Buffer
  ledger po oryginalnym senderze: po append3377D0 brak flush/zmiany listy,
  wyłącznie operacje map CPU pod natywną blokadą. Zapisujemy ostatni pending
  index, pełną barierę32B, kontekst, COMlist/gen i zasoby Before/After.
- COMflush3E3BB4 czyta pendingptr+528/count+534, a powrót3E3BDB poprzedza
  wyzerowanie count. Observer wymaga tego callera, tych samych ptr/count,
  indeksu i pełnego payloadu. Wpis zużywamy raz; pozostałe świadectwa tej
  listy/generacji wygasają po callbacku, także przy nieznanym flush.
- Tylko rozpoznany native alias ogranicza unieważnienie STANÓW do wskazanych
  ID. To nie jest niezależny audyt fizycznego heap nonoverlap. Dla przechwytywanej
  tekstury nadal wymagamy własnego żywego TextureRef/COM, stanu lokalnego,
  klatki i zatwierdzonego grafu/okna życia oraz dowodu GPU/submission.
  Niekwalifikowany alias z NULL nadal unieważnia całą historię i seed.
- Seed zbieramy tylko dla nazwanych geometry/modified depth, wybranej klatki
  i main view, od początku arm (nie dopiero po pierwszym claim). Obserwacja
  rzeczywiście wykonanego reseed, poprawne COM/gen przed/po oraz rzeczywista
  zakwalifikowana bariera są obowiązkowe. Wynik local=0 może pochodzić z native
  missing-global branch, lecz sam brak wpisu nie jest przyzwoleniem na COMMON.
  Brak wykonania/świadka, zmiana stanu i niejednoznaczność mają osobne reason.

Poprawki pełnej ścieżki:
- Bounded tombstones obejmują również wcześniej nieśledzone explicit endpoints.
  Plane1 bez wiedzy o plane0 nie blokuje native proof plane0. Split i utrata
  historii nie są uzdrawiane przez taki fallback. Preserve0 nie omija limitu64.
- count0 zatrzymuje native lookup przed starymi buckets, zgodnie z1DC4F4.
- In-place jest osobną kotwicą, nie self-edge. Wymaga wcześniejszego transferu
  oraz prefix-before-body. Zero-edge in-place nie potwierdza bariery dopisanej
  po snapshotcie. Końcowy stan prefixu musi nadal pokrywać wymaganie body;
  sama wcześniejsza zgodna bariera nie wystarczy po dalszej zmianie stanu.
- Oba natywne compute-root creatory108C954/2FA4C28 używają tych samych
  tables-only helpers co graphics. Camera/palette/constants/merge przywracają
  savedcompute root/tables po heaps, z własnej kopii Binding. Nie używają
  nativeRestoreState do wybierania innego root; bezpośrednie COM przywrócenie
  pozostawia native root cache bez zmian. Nieznany layout blokuje przed komendami.
- ExecuteBundle unieważnia dodatkowe dziedziny stanu. Bazowe committed zasoby
  maski/scene liczone są przez GetResourceAllocationInfo, bez zwiększania512MiB.
  Ledger i seeds zużywają istniejące131072 wpisy; limit1024/listę zachowany,
  MaxStateClaims8 i MaxStateEdges256 pozostają. Retire obejmuje wszystkie piny.
- API6/JSON34/logDepthsetup pokazuje osobno etap przygotowania oraz konkretną
  bramkę bindings. status0 to not_attempted; brak dowodu nie wygląda jak sukces.
  Zachowano wszystkie obrazy, pełne bitowe porównania, CBV, markery/fence,
  lifecycles, token/unikalne Evaluate oraz tolerancje skinningu/world.

Sprawdzenia rzeczywistego kodu, wykonane jednorazowo przed wydaniem:
- Fixture functions captureTextureState/barriers, native alias/reseed/ledger,
  native_texture_state/stateResolve/stateExecuteLists/snapshot/cancel. Engine
  calls i konteksty modelowane, COMidentity z WARP. Przeszły: pending alias bez
  świadka, poprawny seed bez first-use, rozpoznany alias innego zasobu, nieznany
  caller/wildcard, tombstones, plane1-only, granica64, transfer->in-place->ordered
  submission, brak bariery, późna zmiana stanu prefixu, Reset, utrata historii
  i zbilansowanie budżetu po cancel. Fixture wykrył dwie luki (count0 oraz brak
  kwalifikacji źródła przy ustawianiu seed.barrierSeen); po naprawie oba scenariusze
  odrzucają nieprawidłowy dowód, a przypadki dodatnie przechodzą.
- Rzeczywiste restoreComputeTables uruchomiono na D3D12 WARP: inny prywatny root
  i heap, potem przywrócenie oryginału i dispatch bez ponownego wiązania tabel.
  Wynik uint32 bitowo zgodny (0,-0,1,zmienne bity); warstwa debug D3D12 włączona,
  bez ERROR/CORRUPTION. Shader odczytu depth nie zmienił się od próby0.27.0.
- Canary prefiksów API4/API5/API6 i rzeczywisty wrapper snapshot nie nadpisuje
  pamięci poza struct_size. CameraJson sparsowano ściśle: nowe reason/steps,
  not_attempted, wartości boolean i null dla liczby niefinitywnej są poprawne.
- Niezależny review całej ścieżki i ponowny review po poprawkach nie znalazły
  dalszych P1/P2. Dodatkowy audyt potwierdził brak legalnego zero-edge in-place
  w sprawdzonym callerze; kontroli nie osłabiono dla uzyskania dodatniego wyniku.

Nie wykonano nowej próby w grze. Wymagamy pełnego rzeczywistego audytu
input/replay/tag i osobnego certyfikatu kamery po instalacji. Nie przypisujemy
historycznym ujęciom0.27.0 wartości flag, których nie zapisano.


Wydanie0.28.0: Debug i Release zbudowane MSVC19.51/CMake/Ninja, exit0.
Pozostały znane ostrzeżenia vendor u8path, bez nowych ostrzeżeń w zmienionych
funkcjach. ZIP zawiera sześć dozwolonych plików, CRC poprawne, oba DLL i manifest
identyczne bajtowo z Release/źródłem. Rozmiar 787401B; SHA256
88d3af1fa7b2ef6963f1da1685ede2d43f2ff36944d49983457199154a93d86d.
Po walidacji usunięto zastąpiony ZIP0.27.0, staging CPack oraz jednorazowe
fixture, programy i kopie robocze. Zachowano przechwycenia i niezwiązane buildy.


## Rozpoznanie topology_unknown po próbie0.28.0 — 2026-11-17

Bez zmian kodu i bez nowej paczki. Ujęcia01:09:43/53/57, frame51873/52387/52625,
JSON34, potwierdzony hostcvdc.32. We wszystkich: trzy state proofs status2,
producer_status2,1,239,975 porównanych pikseli, input_diff0/replay_diff0,
constants/camera/pixel mapping true. Snapshot SL reason17, bindingreason7,
dlss_setup_step0: nie nagrano kopii wejścia DLSS. producerreason134 opisuje
brak dodatniego połączenia z tagiem; NIE jest wynikiem wykrycia różnic pikseli,
bo producer/tag comparison nie miał jeszcze snapshotu.

Potwierdzony bezpośredni warunek: depthReadBindingReason kończy na
!saved.topologyKnown. W tej funkcji jest za pipeline/root/OM/heaps, przed
viewport/scissor/predication/queries. Nie jest to niedostępność depth ani
niezgodność kamery. Nasza techniczna kopia używa VS/PS i DrawInstanced3,
więc zmienia topologię; brak znanej starej wartości uniemożliwia dokładny powrót.
Reset/ClearState prawidłowo zerują tę wiedzę, a ExecuteBundle ją unieważnia.
Z tych JSON nie da się rozróżnić konkretnego zdarzenia zerującego w danej liście;
nie przypisujemy niezaobserwowanego wywołania Reset/bundle historycznej klatce.
Wywołanie Evaluate jest punktem upscalera, bez gwarancji kompletnego stanu IA/RS.
Nie wolno wpisać domyślnego TRIANGLELIST ani przywrócić zgadywanej wartości.

Proponowane rozwiązanie: zastąpić wspólną WŁASNĄ kopię depth (wejście producenta
oraz wejście DLSS) jednym compute pipeline. Texture2D<float>.Load + asuint
zapisuje do prywatnego RWTexture2D<uint>/R32_UINT. Bez filtrowania i interpolacji,
pełna domena pikseli i kontrola granic dispatch. Prywatny UAV -> COPY_SOURCE
-> UAV, readback/marker i retire jak dotąd. Oryginalny replay ModifyDepth VS/PS
na DSV pozostaje bez zmian. Nie utrzymywać alternatywnego własnego draw-shadera
jako fallbacku; usunąć zastępowany techniczny VS/PS i generowane stare nagłówki.
Oryginalnych tekstur źródłowych nie przełączamy. Wymagamy NPSR z dowodu, a nie
samego PSR. Aktualne0xC0 wejścia SL i0xE0 wejścia producenta zawierają NPSR0x40.
D3D12 primary source: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_states

Compute nie modyfikuje topology/viewport/scissor/OM/graphics root. Nadal zmienia
PSO/compute root/heaps; musi wymagać znanego stanu do dokładnego przywrócenia,
audytowanego native compute tables-only root lub potwierdzonego unset. Zmiana
heaps wymaga powrotu do obu domen descriptor tables; nieznany stan nie może
stać się domyślnym. Predykacja i queries pozostają kontrolami bezpieczeństwa.
To zastąpienie operacji wymagającej IA/RS inną operacją, nie wyłączenie kontroli.

Dalsze warunki sprawdzono w kodzie i porównano z zapisanym wynikiem:
- Potwierdzone w runtime: frame/view/list/generation i trzy state proofs,
  extenty1485x835 zgodne producent/tag, lifecycle1, unikalne Evaluate,
  token/lista/viewport, osobny certyfikat kamery; brak overflow. Budżet własnych
  zasobów ~193MiB z pola mask sparse_storage, limit512MiB pozostaje.
- Nowy helper musi sprawdzić równocześnie wszystkie pozostałe wymagane dziedziny
  bindings (nie tylko pierwszy błąd), format/flags/mip/slice/sample i zgodność
  pełnego zasobu z tagiem. Konkretnego compute root/argumentów ani stanu query/
  predication w punkcie SL obecne JSON nie zapisują: NIE deklarować ich runtime
  potwierdzenia na podstawie powodzenia wcześniejszego producenta z innej listy.
- Alokacje SRV/UAV/output/readback/marker według GetResourceAllocationInfo,
  row pitch i offset markera, budżet oraz wszystkie błędy Map/marker/fence.
  Te etapy SL nie zostały dotąd wykonane. Brak danych nie dowodzi ich powodzenia.
- Po kopii: post-Evaluate commit z niezmiennym token/tag sequence/frame/view,
  pełne porównanie producer output do snapshotu tagu, zero różnic, wszystkie
  markery oraz fence. Aktualny kod ich nie obchodzi. correction_verified może
  powstać dopiero po wykonaniu całego łańcucha, nie po samym usunięciu reason7.
- Błędy wszystkich gate/setup trzeba ujawnić zbiorczo przed pierwszą komendą,
  z dokładnym formatem/flags i oddzielnym statusem not_attempted. Odróżnić
  producer_tag_unavailable od faktycznie porównanego producer_tag_mismatch.

Zakres późniejszej implementacji (do zatwierdzenia): instance_mask.cpp (shader,
zasoby, compute-only gate, snapshot i restore), CMakeLists.txt (CS zamiast
własnych VS/PS), rg_host.h/capture.cpp/frame_readback.cpp (pełne diagnostyki,
wersjonowanie i poprawne etykiety braku danych), manifest i dokumentacja.
Bez nowego frameworka, katalogu ani podnoszenia limitów/tolerancji. Przed paczką
próba WARP z nieustawionymi IA/viewport/scissor/OM oraz pełnym przywróceniem
GS/CS tables, sprawdzenie negatywnych gate/lifecycle/markers i review całości.
Żadnego nowego kodu moda ani buildu w tej analizie nie przygotowano.

## 0.29.0 / cvdc.33 — wspólny czytnik compute

Zrealizowano zatwierdzony zakres opisany powyżej. instance_mask.cpp zawiera
jeden CS Load/asuint dla obu wejść; CMake generuje wyłącznie depth_read_shader.hpp.
Zastąpiono prywatny RTV przez UAV oraz jedną stertę SRV/UAV. Stan oryginalnego
zasobu pozostaje niezmieniony, wymagany jest NPSR. Odtwarzanie obejmuje PSO,
CS root, heaps oraz znane GS/CS tables, bez zmieniania IA/RS/OM/GS root.

Preflight ocenia wszystkie właściwe warunki naraz: wiedzę wiązań i root layout,
query/predication, dimension/extent/format/flags/mip/array/sample oraz NPSR.
API7 dopisuje maski evaluated/failed i opis źródła dla obu wejść, JSON35 i log
wypisują nazwane braki. evaluated=0 to niewykonany etap. Alokacje i Map zachowują
osobne setup_step. Brak snapshotu tagu nie jest już producer_tag_mismatch:
powód175, comparison_performed=false i null licznika w JSON.

Review zachował osobne wymagania graficzne oryginalnego replay: jawna
TRIANGLELIST i zgodność obserwowanego PSO z rzeczywistym drawem (powody176/177).
Kontrole pochodzenia stanów, submission, frame/view, lifecycle/Evaluate, fence,
markery, bitexact porównania i budżety pozostają bez zmian. Żaden wynik testu
poza grą nie oznacza potwierdzenia wejścia DLSS w nowym przechwyceniu.

Weryfikacja 0.29.0 (2026-11-17): Debug i Release MSVC/CMake exit0. WARP z
włączoną warstwą debug D3D12: R32_FLOAT, R32_TYPELESS oraz R32G8X24_TYPELESS
(plane0, SRV R32_FLOAT_X8X24_TYPELESS), rozmiary13x11 i1485x835; zero różnic
bitów i zero ostrzeżeń/błędów. Sprawdzono signed zero i subnormalne floaty.
Użyto rzeczywistego skompilowanego CS i wyodrębnionej bez zmian funkcji
recordDepthRead; własne hooki zastąpiono bezpośrednimi wywołaniami COM.
Bez ustawionego GS root/IA/viewport/scissor/OM odczyt działa. Kolejny Dispatch
bez rebindingu potwierdził odtworzenie wcześniejszego, odmiennego CS root,
PSO, sterty i tables. Odtwarzanie GS tables sprawdzono w review kodu.

Próby preflight objęły 15 jednoczesnych braków, stan NPSR/PSR oraz
niedozwolone flagi zapisu, nieznaną historię i nieprawidłowy pusty root z table.
Actual CameraJson przechodzi strict parser: null bez porównania, liczba po
porównaniu, wszystkie nazwane braki. Canary rzeczywistego wrappera API
potwierdził ograniczenie kopii dawnych prefiksów; rozmiar starego API6 jest
zgodny z początkiem dopisanego API7.

W review poprawiono dwie luki: zachowano topologię i zgodność PSO oryginalnego
replay, a niezależne warunki wiązań producenta są oceniane przed jego wczesnymi
wyjściami. Nieznany deskryptor pozostawia jego bity jako nieocenione. Ponowny
review nie wykazał dalszych blokujących problemów. Nie wykonano testu w grze.

ZIP0.29.0: 787862B, SHA256
9cb4bace2428a6d60b7c6b6c3d491a334fe075713deed815673757893dfafc63.
CRC, lista sześciu plików oraz pełna zgodność bajtów z Release i manifestem
cvdc.33/cameraAPI7 sprawdzone. Tymczasowe próby usunięto po weryfikacji.

## Awarie 2026-11-17 — natywna pula BufferRef, rozpoznanie bez poprawki

Trzy raporty REDEngine: 02:14:25 (cvdc.32), 02:17:48 oraz02:21:03
(cvdc.33). Ten sam read AV C0000005, EXE+2FA84E6; ostatni wystąpił
około65s po ukończonym F8. Drugi przebieg nie miał F8. Zainstalowane oba DLL
są bajtowo zgodne z Release0.29.0 — wykluczono mieszaną paczkę.

Zdumpowane konteksty rozwinięto według rzeczywistych PE .pdata/.xdata, bez
zgadywania RBP/RSP. Łańcuch2E92B2C ->3445AC ->344C50 tworzy bufor używany
potem w opisie geometrii RT:2FA819C ->2FA8434. Wynik CreateBuffer trafia
przez współdzielony rekord do descriptor+CC. We wszystkich trzech wynosi0;
żądania są dodatnie:0x91A00,0x2000,0x2300 bajtów.2FA84D6 odczytuje ID,
odejmuje1, mnoży przezB0 i w2FA84E6 indeksuje device+5C0B00 poza kontenerem.

Najnowszy dump zawiera nagłówek natywnego kontenera device+5C0AE0:
freeCount(+08)=0.344C50 sprawdza tę liczbę i przy <=0 zwraca zerowy ID.
Pojemność potwierdzona kodem wynosi32768 wpisów; to odrębna pula od limitu
4096 raportowanych mesh proxies i od własnych budżetów pamięci moda.
Stąd konkretny mechanizm zerowego uchwytu: brak wolnych identyfikatorów,
nie zerowy rozmiar żądania. Nie utożsamiamy go z udowodnionym brakiem VRAM.

Zwalnianie natywne34BF28 oraz2FA5EE0 oddaje slot/zwiększa freeCount przed
zwolnieniem prywatnego payloadu/COM. COM AddRef sam w sobie nie dowodzi
zatrzymania natywnego BufferRef. Review: nasze GPU buffers powstają przez COM,
bez użycia tej puli; mesh_proxy::d_dtor bezwarunkowo wywołuje oryginał,
przepełnienie4096 slotów raportowania nie pomija destruktora. Rejestr encji
używa WeakHandle; obserwatory aliasów/UpdateBuffer nie nabywają natywnego
BufferRef i przekazują oryginał. aa1f8 to zwykły wrapper Execute, nie dowód winy.

Ograniczenie dowodu: minidump udostępnia tylko5 nagłówków z32768 slotów,
nie historię alokacji, zwolnień ani wszystkie struktury właścicieli. Sam
freeCount=0 nie wskazuje, kto przetrzymał wpisy, ani nie wyklucza pośredniego
błędu hooka/ABI lub innego moda. Nie uznano przyczyny wyczerpania za ustaloną.
Nie zmieniono limitu, nie pominięto alokacji ani kontroli i nie zbudowano poprawki.
Użytkownik zgodził się na porównanie tego samego zapisu/trasy przez>=5min
bez obu DLL paczki, z pozostałymi modami i RT/DLSS bez zmian. Wynik oczekiwany;
brak awarii w pojedynczej próbie nie dowodzi samodzielnie winy konkretnego hooka.

F8 z02:19:50/53/56: complete=true, strict JSON także dla rigów. Kamera po DLSS
verified, wszystkie preflight failed=0; trzy state proofs potwierdzone,
producer replay/camera/constants/pixel mapping/Evaluate potwierdzone.
Porównano pełne1239975px dla każdego; input/replay/tag różnice0,
invalid_pixels=0, correction_verified=true. Sprawdzono też pliki: pełne bajty
native depth i osobnego dlss_input_depth są równe, wszystkie floaty finite,
maski mają wyłącznie etykiety przypisanych NPC. RGB po DLSS2560x1440.
W tych próbach weapon_input_pixels=0, więc nie kończą walidacji scen z bronią.

Widoczne etykiety28/26/30; eksportowane próbki skinningu201/249/191,
wszystkie z potwierdzonym GPU/world, bez konfliktów nazwanych kości.
Drugi capture ma sample_collection_incomplete=true — zakres obserwacji
niekompletny pozostaje jawny, bez odrzucania poprawnych obrazów. Nie oznacza
to uszkodzenia JSON ani nie unieważnia już potwierdzonych eksportowanych próbek.
Maski nadal częściowe według kontraktu; nie zadeklarowano pełnego ground truth.

Dalszy przegląd tych samych F8: zweryfikowano każdą eksportowaną próbkę,
nie tylko flagę zbiorczą — npc_id i mask_label zgadzają się z NPC, rig_id ma
istniejący plik w rigs/, status GPU=1, different_words=0, QS/palette zgodne,
końcowy komponent zgodny. Liczby definicji rigów41/38/38 (współdzielone w
capture, nie liczba osób). Konfliktów nazwanych kości0 we wszystkich trzech.
Przegląd RGB/maski/pose_check po DLSS wykazuje wizualne pokrywanie postaci w
ruchu; nie dowodzi dokładnej temporalnej segmentacji DLSS. Drugi capture ma
sample_collection_incomplete mimo poprawnych249 eksportowanych próbek.
Aktualny JSON nie zachowuje identyfikatora i wyniku każdej nieudanej próby
skinning_snapshot, więc nie przypisano ostrzeżenia konkretnemu NPC ani materiałowi
na podstawie samej różnicy list. Nie zmieniono semantyki tej kontroli.

## Przyczyna sample_collection_incomplete w F8 02:19:53 — dalsza korelacja

Porównanie pełnych zakresów main GBuffer ze zbiorem obserwowanym i zapisanymi
próbkami pozwoliło wskazać konkretny brak, mimo braku rejestru odrzuceń:
219 unikalnych (npc_id,owner_generation) w pierwszym F8 =219 zaobserwowanych,
254 w drugim przy253 zaobserwowanych,192 w trzecim =192 zaobserwowanych.
Po odjęciu NPC spoza końcowej maski:201/249/191 zapisanych próbek. W drugim
brakuje dokładnie jednej generacji widocznego proxy: NPC1539, mask_label71,
owner_generation2121, proxy_handle14183, mesh_hash91803852af7f636b.
Draw85107 (360 indeksów) i86414 (12), frame23092, view0, GBuffer.

Oba drawy mają wpisy pominięcia maski:85107 blend/depth bias838,
VS4b6312c5df247309cfaaa1b1007f5605;86414 nieaudytowany PS,
VS63b953ceda8a5e56c1ab75dbbcac0962. Odczytano oryginalne kontenery z
lokalnego shader_final.cache2.5 i zdeasemblowano DXC. Oba VS wiążą wyłącznie
CBV, korzystają z POSITION/INSTANCE_TRANSFORM; brak SRV/t10 i
INSTANCE_SKINNING_DATA. Metadata technik cache kwalifikuje je jako MeshStatic:
pierwszy mesh_decal* (m.in. renderstage_gbuffer_regular), drugi metal_base /
metal_base_cyberware_customization w renderstage_gbuffer_velbuff_regular.
Nie jest to pominięty hash zwykłego odczytu palety w VS. Nie ustalono nazwy
konkretnego komponentu z samego hash siatki; nie zgadujemy, że to określone
ubranie, naklejka lub włosy. CPU inventory ma kilka komponentów bez runtime source.

Ścieżka kolektora: OnOwnedDraw odpytuje skinning_snapshot dla każdego zakresu
obserwowanego NPC, bez klasyfikacji stosowalności obserwatora. SkinAtAppend może
zwrócić pusty record; snapshot zwraca wtedy RG_E_UNAVAILABLE. Każdy taki wynik
ustawia skinningIncomplete=true, bez odróżnienia oczekiwanego braku dla drawu
nieodczytującego palety od rzeczywistego braku wymaganej próbki. Brak rekordu
tej generacji i powyższa kwalifikacja drawów wyjaśniają ostrzeżenie. Pozostałe
próbki ciała/głowy NPC1539 mają własne, potwierdzone powiązania; flagi nie należy
interpretować jako braku całego szkieletu. Nie wykluczono dodatkowych krótkich
odrzuceń, których aktualna diagnostyka nie przechowuje.

Wniosek zweryfikowany niezależnym review: klasyfikacja dotyczy braku odczytu
palety przez te drawy, nie braku rigu ani wykluczenia wcześniejszej deformacji
compute. Proponowana poprawka (NIE wdrożona): jawne not_applicable_to_palette_observer
wyłącznie dla precyzyjnie audytowanych dróg, z hash/proweniencją i przyczyną.
Oczekiwany brak nie powinien być collection failure. Nie potwierdzamy dla niego
pozy, nie poszerzamy whitelist maski i nie usuwamy błędów rejestracji, overflow,
nieznanych shaderów lub braków na właściwych drogach. Należy zachować szczegółowy
powód nieudanego snapshotu i oryginalny status przed końcowym GPU resolve.
Kod/build moda niezmienione, tymczasowy bytecode i deasemblacje usunięto.

## Wykonawcze sprawdzenie kwalifikacji braku palety — 2026-11-17

Na żądanie użytkownika wykonano jednorazową próbę MSVC poza modem. Harness
kompilował rzeczywiste typy z render_collector.hpp oraz niezmienione funkcje
ResetSkinningFrame, CopySkinningSample i OnOwnedDraw. Zapisane zakresy F8
posłużyły do odtworzenia254 unikalnych obserwowanych generacji proxy.
Host był zastąpiony kontrolowaną atrapą:253 poprawne próbki i brak rekordu dla
2121. Niezmieniony kolektor reprodukuje incomplete=true. W kopii funkcji,
wyłącznie w harnessie, dodano obsługę jawnego wyniku oczekiwanego braku.
Ta gałąź zachowuje253 próbki i nie ustawia flagi; dwukrotny draw brakującej
generacji również nie zmienia wyniku. Próba zakończona exit0.

Sprawdzono negatywnie: nieznany draw, rzeczywisty brak wymaganej próbki,
RG_E_ARG, RG_E_FULL, błąd rejestracji watch, status5 próbki, konflikt world,
wyczerpanie CPU64MiB i zakres spoza watch. Dotychczasowe błędy pozostają.
Jeżeli rekord istnieje także przy draw nieodczytującym palety, zostaje skopiowany
i kontrolowany — nie wolno implementować bezwarunkowego pomijania całego drawu.

Niezależny reviewer przejrzał harness i uruchomił jego exe (oba PASS). Ograniczenia
próby są jawne: dane próbek i draw IDs były syntetyczne, odtworzono zestaw
generacji, nie pełny przebieg wszystkich drawów. Stosowalność była zadana przez
atrapę; ten test NIE potwierdza przyszłego klasyfikatora rzeczywistego PSO ani
jego integracji/runtime. Potwierdza skutek i bezpieczeństwo konkretnej gałęzi
kolektora dla wymienionych wyników. Pliki testu usunięto; kod moda niezmieniony.

Dalszy przegląd wykazał warunki konieczne implementacji:
- Klasyfikacja dotyczy RZECZYWISTEGO drawu; nie może być dziedziczona z appendu,
  batcha ani innego shadera tej samej siatki. Zmiana VS między drawami jest legalna.
- Kwalifikacja musi być niezależna od wyniku whitelist maski. Obecne check(d,p)
  kończy się przy nieaudytowanym PS PRZED kontrolą GS/HS/DS i layoutu. Samo
  reason=UNKNOWN_SHADER lub paletteLayoutReason nie potwierdza drogi bez palety.
  Wymagane osobne świadectwo z oryginalnego CreateGraphicsPSO: audytowany VS,
  zgodny IA/layout i brak dodatkowych geometry stages/stream output; odczyt
  aktualnego PSO z potwierdzonego kontekstu drawu. Nie zmieniać whitelist maski.
- Walidacja klienta, aktywnego callbacku, indeksu, generacji/zakresu i overflow
  ma pierwszeństwo przed oczekiwanym brakiem. Istniejące próbki i statusy błędów
  pozostają kontrolowane. Brak klasyfikacji jest niepewnością, nie not_applicable.
- Zachować legacy skinning_snapshot i jego zachowanie dla starszych klientów.
  Świadectwo stosowalności może być nowym, rozmiarowanym zapytaniem dopisanym
  do końca host API, a nie zmianą sizeof wymaganego przez legacy snapshot.
  Zgodność identyfikacji hosta/wersji pozostaje wymagana.
- Zapis przyczyn i świadectw jest rozliczany w CPU64MiB; overflow odrzuca capture,
  nie ucina dziennika. Not_applicable nie ustawia potwierdzenia GPU/szkieletu
  ani nie wyklucza wcześniejszego compute deformation.

Nie deklaruje się pewności działania jeszcze niezaimplementowanego runtime.
Ustalony kierunek eliminuje wykazany błąd kwalifikacji przy zachowaniu błędów
w odtworzonych przypadkach. Pozostałe źródła starej flagi, które nie miały zapisu
zdarzeń, nie zostały arbitralnie uznane za nieistniejące.

## 0.30.0 / cvdc.34 — implementacja kwalifikacji drawów palety

Wdrożono osobne, dopisane zapytanie skinning_draw_status (skinning API10),
bez zmian legacy snapshot i rg_skinning_sample. JSON36. on_pso kwalifikuje dwa
wcześniej audytowane VS niezależnie od mask check/PS. Wymagane oryginalne VS,
brak GS/HS/DS/SO, zgodny POSITION i trzy INSTANCE_TRANSFORM bez semantyk
skinningu. Klasyfikacja aktualnego drawu sprawdza rzeczywisty PSO/list generation,
IA stream48/64, frame/view, zerowe draw flags i dokładny node zatwierdzonego grafu.
Epoch callbacku jest zamrożony przed klasyfikacją i sprawdzany przez zapytanie.
Nie dziedziczymy świadectwa z appendu lub poprzedniego drawu.

Nowy wynik nie zastępuje ani nie tworzy próbki. Wyłącznie brak legacy rekordu
RG_E_UNAVAILABLE może dostać not_applicable_to_palette_observer. Istniejące
rekordy pozostają kontrolowane. Ciało/głowa używają dotychczasowych certyfikatów,
bez fallbacku i bez zmiany tolerancji. Whitelist i shadery masek bez zmian.

collection_events zapisuje oczekiwany brak, błędny snapshot, pierwotny status
próbki, konflikt append-world i błąd resolve; przechowuje draw/NPC/generację,
mesh/VS oraz przyczynę i etap. Braki ID/statusów są null. Pełne zdarzenia trafiają
do JSON; log ma licznik i pierwsze8 pozycji. Pojemność wektora rozliczana w CPU64MiB.
Próbka jest rozliczana przed rezerwacją jej eventu, a overflow zatrzymuje dalsze
kopiowanie i odrzuca capture. Żadnej kwalifikacji GPU z samego not_applicable.

Review całej ścieżki znalazł dwie luki: zsumowanie próbki i rezerwacji eventu
mogło przekroczyć budżet oraz brakowało kontroli konkretnego node/low-level flags.
Obie poprawiono, wraz z zamrożeniem epoch przed klasyfikacją. Ponowny niezależny
review nie znalazł dalszych blokujących problemów. Odrębny crash BufferRef
pozostaje przedmiotem analizy; nie jest naprawiany ani omijany w tej paczce.

Weryfikacja0.30.0: Debug i Release MSVC/CMake exit0. Jednorazowy harness
kompilował rzeczywiste classifyPalettePso, classify_skinning_draw, nowe zapytanie,
legacy snapshot, OnOwnedDraw, budżetowanie eventów i ich eksporter. Atrapy
zastępowały środowisko PSO/listy oraz rekordy, a254 generacje pochodziły z F8.
Łańcuch zachował253 próbki i jawny expected event bez incomplete. Oba audytowane
VS przechodziły; inne hashe, GS/SO, błędny layout/semantyka skinningu były odrzucane.
Negatywnie sprawdzono niezatwierdzony node, SYSTEM flags, nieznane PSO/IA,
zmianę epoch, overflow, obcego klienta, brak callbacku, błędny indeks/rozmiar,
błąd rejestracji, istniejący rekord oraz osobno zsumowany koszt próbki+eventu.
Ten ostatni przypadek reprodukował granicę wykrytą w review; budżet nie został
przekroczony bez odrzucenia. Zmiana PSO przy tym samym proxy nie dziedziczyła
wcześniejszej kwalifikacji. Static_assert potwierdził zachowany rozmiar starego
prefiksu rg_host; rzeczywisty exporter przechodzi strict JSON i null dla braków.
Reviewer uruchomił końcowy harness niezależnie (exit0) i nie znalazł blockerów.
Nie wykonano testu w grze; środowisko nagrania w harnessie było kontrolowane.

ZIP0.30.0:792324B, SHA256
053a20c1b7d0907b34bba856a11512550c3032a189b3f168d58a42eb6be1178d.
CRC, sześć wymaganych plików, dokładna zgodność z Release i źródłowym manifestem
cvdc.34/skinningAPI10/cameraAPI7 sprawdzone. Jednorazowy harness, backupy robocze,
staging CPack i wcześniejszy ZIP usunięto po weryfikacji. Dane gry zachowano.

## Próba0.30.0 w grze — 2026-11-17 16:23

Sześć nowych F8:16:23:26/30/35/42/47/49, complete=true, JSON36, oba DLL
cvdc.34/skinningAPI10. Strict JSON także dla rigs; wszystkie eksportowane próbki
mają poprawne npc_id/mask_label/rig_id oraz dokładne palety GPU i zgodny world.
Liczby próbek45/36/31/67/68/47 (razem294), widoczne etykiety21/17/14/24/24/14.
Brak konfliktów kości, sample_collection_incomplete=false we wszystkich.
collection_events puste: nie wystąpiły audytowane oczekiwane braki ani nowe
odrzucenia; NIE potwierdza to jeszcze konkretnego wariantu starego NPC1539.
Maski: zero depth_disagreement i ambiguous_native_pixels. Pokrycie nadal częściowe.

Pierwsze dwa ujęcia bez broni: pełne1239975 porównań, input/replay/tag różnice0,
correction_verified=true. Ujęcie16:23:35 z nożem:137885 pikseli korekty broni;
16:23:42 z pistoletem:52104. Oba mają dokładny producer replay i pełny łańcuch
geometry-input/output/tag/Evaluate, correction_verified=true. Różnica między
zapisanym native a tagged depth dotyczy wyłącznie native>=0.9, ale świadectwo
wynika z pełnego replay, nie z wyłączenia tego przedziału z porównań.

Dwa ostatnie ujęcia z karabinem z optyką: frame32846/32879,
producer_reason132=GEOMETRY_INPUT_MISMATCH.2521/2494 piksele wejścia producenta
różnią się od zapisanego geometry depth; replay_differences=0 oraz
tag_differences=0. State proofs, binding preflight, camera/constants/pixel mapping,
markery i fence poprawne; invalid_pixels=0. correction_verified=false i status
kamery jawnie depth_correspondence_unverified. Dane nie zostały fałszywie
potwierdzone. Weapon input pixels213862/223341. Nie ustalono jeszcze, który zapis
lub moment odczytu wywołuje różnicę wejścia; nie przypisujemy winy optyce na
podstawie wyglądu broni. Zapisany native/tag nie jest snapshotem wejścia producenta,
więc nie wskazuje pozycji tych2521/2494 różnic. Obserwacja grafu wykazuje również
późniejsze użycia/zapisy geometry depth; nie utożsamiamy deklaracji z dowodem
rzeczywistego modyfikującego drawu tej klatki. Nie zmieniono tolerancji ani kodu.

Log sesji16:19:01 kończy się odłączeniem DLL o16:24:10 i nie ma wpisu crash.
Użytkownik nie wykonał jeszcze przejazdu porównawczego bez naszej paczki;
nie rozstrzygnięto przyczyny wyczerpania natywnej puli BufferRef.

## Rozpoznanie różnicy wejścia ModifyDepth — bez buildu, 2026-11-17

Prześledzono źródła i dane frame32846/32879 (16:23:47/49). Potwierdzona ścieżka:
1. PostGBufferOverrides / ModifyDepth (e37/m5 w tej samej sygnaturze grafu):
   po rzeczywistym oryginalnym fullscreen draw observe_depth_draw zapisuje
   texture t0 przez wspólny compute Load/asuint do prywatnego R32_UINT i jego
   readback inputCopy. Oddzielnie zachowuje wynik i replay oraz GPU CBV/markery.
2. Później, przed SetStreamlineConstants w TXAA_Blurs (e58/m2), RecordPair
   rozwiązuje ponownie61f178d4 i kopiuje plane0 tej samej tekstury do preDlss.depth.
   Wymagane frame/view/extenty, rowBytes=width*4, footprint offset/rowPitch i
   indywidualny marker są sprawdzane; stripping paddingu jest poprawny.
3. Przed Evaluate snapshot rzeczywistego tagged debf0c27, lifecycle1, używa
   wspólnego czytnika compute i oddzielnego markera. Producent/replay/tag są równe.
4. CPU audit porównuje inputCopy z pkt1 do zapisanej preDlss.depth z pkt2.
   Te wersje mają2521/2494 różnych słów. reason132 jest właściwym wynikiem
   obecnego warunku, nie pomyleniem z producer replay/tag mismatch.

Tożsamość COM, frame i zgoda stanu nie dowodzą niezmienności zawartości między
pkt1 i2. Zatwierdzony graf dowodzi jednoznacznego ModifyDepth na submission
łańcuchu, ale nie kontroluje pełnej historii późniejszych zapisów do jego wejścia.
Nie znaleziono błędu footprintu, rowPitch ani indeksowania w obu ścieżkach.
Load/asuint nie wykonuje konwersji, interpolacji ani dopasowania zwykłych float32.
Nie uznano przez to wszystkich możliwych przyczyn odczytu GPU za wykluczone.

Graph003 ma frame31130 i sigd7670953cff0bf7e, zgodną z sygnaturą F8, lecz
jego census obejmuje wcześniejsze300 klatek, nie frame32846/32879. Sprawdzono
DAG osobno dla typu1: e37 ->38..50 ->51..53 ->54..58. Po ModifyDepth a przed
pre copy61f178d4 ma deklaracje zapisu (access2) w:
- e37/m9 SetRenderTargetsGBuffer, potem RenderElements/m10;
- e50/m27 RenderBackground;
- e53/m8 i/m11 SetRenderTargetsMain, potem RenderElements/m9 i/m12.
InitUpscaledDepth występuje w e53/m18, przed późniejszym pre copy. Nie wybieramy
wymienionego węzła jako sprawcy wyłącznie na podstawie deklaracji lub nazwy.
Transparents_WeaponAndScreen w tym census deklaruje odczyt(access1), nie zapis;
nie przypisano więc automatycznie winy lunecie ani temu przebiegowi.

Zapisane native/tag różnią się wyłącznie w obszarze native>=0.9 (213862/223341px).
Liczba tych pikseli jest równa licznikowi weapon_input_pixels wcześniejszego
producer input, ale to nie wyznacza lokalizacji2521/2494 różnic wejścia.
Nie ma NaN/Inf/subnormal ani ujemnego zera w zapisanych native/tag. Zera55/36
nie są liczbą różnic. Sam shader ModifyDepth ma gałąź reprojekcji/zmiany zakresu
z zależnością od b0/b1/b6/b12 — nie wolno odtwarzać wcześniejszego wejścia
arbitralną liniową odwrotnością albo epsilon. CPU zapis nie zawiera pełnego
zamrożonego b6/b0 potrzebnego do takiej analizy, tylko hash/wybrane sprawdzenia.

Ograniczenie rozpoznania: inputCopy, targetCopy/replayCopy i pełne stałe są
zwalniane po audycie; aktualny eksport nie zapisuje wcześniejszego inputCopy,
mapy różnic ani chronologii rzeczywistych zapisów. Nie można z istniejących
plików wskazać konkretnego piszącego drawu ani rozstrzygnąć definitywnie między
późniejszą modyfikacją zasobu a pozostałymi niewidocznymi zdarzeniami odczytu.
Wniosek niezależnego review jest zgodny z powyższą granicą dowodu.

Konieczny następny dowód (do uzgodnienia, NIE implementowany): zachować pełny
istniejący snapshot wejścia producenta i zamrożone stałe, porównać bitowo z późną
głębią i wyeksportować współrzędne/wartości różnic. Dla TEJ SAMEJ klatki zachować
submission/list generations oraz faktycznie związane writable views/PSO/rodzaj
komendy. Snapshoty po kolejnych etapach powinny zawęzić pierwszy zmieniający
węzeł, potem draw/clear/copy/dispatch/alias. Odczyty muszą respektować rzeczywiste
stany — nie wolno wstawiać SRV odczytu podczas DEPTH_WRITE ani zgadywać StateBefore.
Użyć istniejących observerów i pełnych porównań, budżetów/fence/markerów, bez
usunięcia reason132 ani promowania późnego geometry depth do wejścia DLSS.

W tym rozpoznaniu nie zmieniono kodu, tolerancji ani źródłowych przechwyceń,
nie przygotowano buildu. Roboczy bytecode oryginalnego PS/deasemblację usunięto.

## 0.31.0 / cvdc.35 — wejście ModifyDepth i dziennik tej samej klatki

Camera API8 dopisuje camera_depth_input_pixels i camera_depth_trace na końcu
rg_host. JSON37. Skinning API10, mask6, owner1 i legacy prefiksy są zachowane.
Eksport ponownie wymaga fence/markerów istniejącego inputCopy/constantsRb;
nie nagrywa drugiej, późniejszej kopii wejścia. DDS R32_FLOAT zachowuje bity
compute R32_UINT. Pełna mapa R32_UINT 0/1 musi dać licznik audytu bit-exact.
Nie zmienia to reason132, replay/tag comparisons ani correction_verified.

Journal przygotowuje storage przed nagrywaniem grafu, lecz publikuje klatkę
dopiero po wszystkich alokacjach arm. Obejmuje wszystkie workery tej klatki;
filtr źródłowego COM następuje po rozpoznaniu rzeczywistego t0 producenta.
Nie kończy obserwacji przy callbacku snapshotu (CPU może nagrywać w innej
kolejności). PrivateDepthWork wyklucza własne replay, w których g_om omija
zwykłą obserwację. Dziennik nie wstawia dodatkowych komend GPU ani barier.

Hooki COM: Draw12, Indexed13, CopyTexture16, CopyResource17, CopyTiles18,
Resolve19, ClearDSV47, Discard51, Indirect59; dla zweryfikowanego interfejsu4:
ResolveRegion64, BeginRenderPass68, EndRenderPass69. Alias i Bundle używają
istniejących hooków26/27. Typy i sloty sprawdzone z SDK26100 C-vtable.
Zakładanie/odpinanie jest symetryczne, bazowy obszar VirtualProtect sięga59.
Pierwotne argumenty/wywołania są przekazywane bez zmiany; poza capture obserwacja
kończy się na wczesnej kontroli frame. Nie dodano nowych hooków natywnych gry.

Mapa grafu powstaje przy tej samej walidacji type1 co maska. CPUtype0 jest
pomijany. Wspólny submission_rank pozwala porównać tylko niezerową, identyczną
generację listy; member_order nie porządkuje różnych workerów. Brak/niejednoznaczny
leaf, nieznany cel, alias/bundle/render-pass/indirect oraz nieznany PSO są jawne.
target_matches=true oznacza ten sam COM, null nieznany cel. Pole depth_write
pochodzi z oryginalnego PSO w istniejącym census; brak obserwacji nie znaczy false.
Żaden wpis nie stanowi samodzielnego potwierdzenia, że dany piksel się zmienił.

4MiB entry storage, 1024 pojedyncze resource pins i dwie mapy8192 nodes są
rozliczane w host CPU64MiB; kopie klienta w jego CPU64MiB. Kap sprawdzany jest
przed wzrostem wektora, overflow nie obcina listy. Resource pins idą przez retire.
Oba DDS dodano do limitu obrazów, needed i allowlist/RemovePending. JSON ze
stałymi i zdarzeniami powstaje przed sprawdzeniem wolnego miejsca.

Niezależny review znalazł i po poprawkach sprawdził: przedwczesne uzbrojenie
klatki, nieudowodniony porządek cross-list, brak oznaczenia unknown target,
nierozliczoną roboczą mapę grafu i błędne pola formatu wejścia. Nie zwiększono
tolerancji, nie usunięto istniejących kontroli. Runtime i przyczynowość różnic
w ujęciach z karabinem wymagają nowych danych; crash BufferRef nie jest naprawiony.

Weryfikacja 0.31.0: Debug i Release MSVC/CMake exit0. Jednorazowy harness wykonał
rzeczywiste DepthDifference, Metadata, WriteDds i RemovePending: signed-zero,
1ULP, NaN payload, infinity, błędny extent, JSON z escaping/null oraz ochrona
obcych plików i sprzątanie obu nowych DDS — PASS. Osobny strict parser JSON37
oraz odczyt nagłówków DX10 i payloadów DDS potwierdził formaty41/42 i pełne bity.
Harness12 rzeczywistych wrapperów COM potwierdził wszystkie argumenty i jedno
wywołanie oryginału; nie zastępuje to testu zakładania hooków w grze. Sloty
sprawdzono również programowo z C-vtable SDK26100. Rzeczywisty comparator
sprawdzono dla type1, samej generacji oraz unknown przy cross-list/list_id0.
Stary tekstowy prefiks rg_host zachowany. Końcowy niezależny rereview nie znalazł
nowych blokujących luk. Dwa ostrzeżenia C4996 u8path w upstream pozostają bez zmian.

ZIP 0.31.0: 803548 B, SHA256
81f23f7d957a1d11a159fe67b1b7dd7e212d17ec92ae27e180c2951abce112c5.
CRC i dokładna allowlist6 plików poprawne; oba DLL oraz licencje/manifest zgodne
bajtowo z Release. Załadowany eksport build identity potwierdza ABI2,
cvdc.35/mask6/skinning10/camera8 i odrzuca ABI1. Nie uruchamiano gry w ramach
tej weryfikacji. Odbiór wymaga nowych F8; nie deklarujemy naprawy różnic132
ani awarii BufferRef. Pliki robocze i poprzedni ZIP usunięte po weryfikacji paczki.

## Odbiór 0.31.0 — siedem F8 z 2026-11-23

Przechwycenia 00:09:22/27/33 i 00:12:42/50/54/59, sesja logów 00:05:55.
Wszystkie complete=true, wersja0.31.0, JSON37. Sprawdzono rzeczywiste nagłówki
i rozmiary wszystkich DDS, strict JSON capture i 165 definicji rigów. Każde
wejście ModifyDepth ma 1485x835, pełne1004 słowa zamrożonych stałych; mapa R32_UINT
jest dokładnie równa bitowej różnicy między input i pre_dlss/depth w każdym
pikselu. Post RGB/depth2560x1440. Nie zmieniono źródłowych przechwyceń.

| F8 | Różnice input/saved geometry | Audyt depth | Audyt kamery po DLSS |
| --- | ---: | --- | --- |
| 00:09:22 | 0 | verified | verified |
| 00:09:27 | 0 | verified | verified |
| 00:09:33 | 0 | verified | verified |
| 00:12:42 (nóż) | 0 | verified | position_mismatch |
| 00:12:50 (karabin z optyką) | 2495 | reason132 | macierze verified, depth unverified |
| 00:12:54 (karabin z optyką) | 2490 | reason132 | position_mismatch |
| 00:12:59 (pistolet) | 0 | verified | verified |

We wszystkich siedmiu replay_differences=0, producer_tag_differences=0,
invalid_pixels=0, state proofs i producer constants/camera/pixel mapping verified.
Różnice geometry/tag w scenach z bronią to osobna, oczekiwana modyfikacja wejścia
DLSS; nie mylić jej z2495/2490 różnicami wcześniejszego input względem geometry.

Obie niezerowe mapy pokazują obrzeża szkła optyki, potwierdzone oglądem wycinków
RGB z naniesionymi rzeczywistymi różnicami. Bounding boxes w native:
00:12:50 x961..1151,y555..742; 00:12:54 x957..1149,y557..742.
Wszystkie różniące się późniejsze wartości są większe od wcześniejszych;
maksymalne przyrosty około0.0002979/0.0002977. Nie ma zer/NaN/Inf w tych pikselach.

Dziennik obu frame wskazuje jeden zaobserwowany indexed draw z potwierdzonym
celem geometry depth, depth-write=true, GREATER_EQUAL i viewport MinDepth0.9,
MaxDepth1 między snapshotami: graph53/member13, CRenderNode_RenderElements,
VS8828227dde9fbfc7079a1f0c4d405595. Pozostały indexed draw oraz RenderBackground
mają depth-write=false. W pięciu ujęciach bez różnic nie ma takiego writable
draw między punktami. To silnie wskazuje późniejszy depth pass optyki, lecz
coverage_unknown=true oraz brak per-draw snapshotów/markerów nie uprawniają
do ogłoszenia pełnego dowodu przyczynowości każdego piksela.

Osobno kontrola pozycji SL kontra cb12 viewToWorld odrzuca Z:
00:12:42 różnica0.0000991821m przy limicie0.0000957598m;
00:12:54 różnica0.0000839233m przy limicie0.0000765371m.
GPU projection jest verified; źródłowe world/view i SL axes są dostępne.
Tak małe przekroczenie nie dowodzi przesunięcia klatki ani nie uprawnia do
podniesienia tolerancji. Wymaga rozpoznania pochodzenia i błędu arytmetyki
pozycji, zanim zmienimy warunek. max_position_error pozostaje null, ponieważ
funkcja wraca przed przypisaniem zagregowanego wyniku — zapis przyczyny nie
powinien tracić zaobserwowanej liczby przy odrzuceniu.

Znaleziono również błąd diagnostyczny: graph_probe::Shaders.h nie jest zerowane,
gdy dany etap nie ma bytecode/has, natomiast traceDepthCommand kopiuje oba hashe
bez kontroli shaders.has. Pole PS równe20000000000000002f00000000000000 nie
stanowi wiarygodnej identyfikacji. Wymagana późniejsza poprawka eksportu
nieznanego/brakującego etapu jako null i propagacja maski obecności; nie używać
tego PS hasha do audytu lub whitelisty. Nie zmieniano teraz kodu ani API.

457/457 eksportowanych próbek ma dowód GPU/source/world/draw, collection jest
kompletna, konflikty w checks0, brak graph fallback. Widoczne ID8/10/14/18/14/16/16.
To nie jest nowa deklaracja kompletności wszystkich rigów/materiałów ani
wizualnego dopasowania każdego szkieletu. Log kończy się normalnym unload00:13:43;
ta sesja nie rozstrzyga osobnego crasha BufferRef. Użytkownik wcześniej zgłosił
brak crasha na trasie/misji Motorbreath z wyłączoną paczką; wynik porównania
REDGraph bez kolektora nie został jeszcze przekazany.

## 0.32.0 / cvdc.36 — rozpoznanie i implementacja wspólnego sposobu

Rozpoznanie przed kodem:35 zachowanych próbek z GPU b1 i SL position, w tym
obie odrzucane kamery i starsze próby. Każda ma exact float32(int32 row38)*2^-17
równy SL.position. Dwa odrzucenia wynikały z innego źródła porównania — translacji
inverse cb12. Native7ee736..7ee773 konwertuje source int32 przez cvtdq2ps/mulss
do node+1a0/1a4/1a8; stała37b97dc w PE wynosi dokładnie2^-17.7eebb6..7eebc6
kopiuje XYZ do publicznego Constants.position, call7eecb2/return7eecb8.
Nowe adnotacje audytu są w engine_250.hpp; bez nowych hooków i zgadywania adresów.

Wspólna reguła dla późniejszych zmian głębi nie zależy od optyki, hasha materiału,
położenia w kadrze, zakresu0.9 czy liczby zmienionych pikseli. API9 dopisuje
producer_chain_verified, przyczynę, wejściową tożsamość i świadectwo snapshotu,
relation do późniejszej geometrii oraz licznik niepoprawnych pikseli producenta.
Całe obrazy input/target/replay/tag nadal są porównywane bitowo, stałe/mapowanie/
stany/markery/fence pozostają obowiązkowe. Nowy dowód wymaga tego samego
zaobserwowanego źródła (inny COM nie jest zgadywany). Późniejszy snapshot ma
niezależną relation:0 unavailable,1equal,2changed,3different resource.

Legacy correction_verified i camera gpu_link_verified nie zmieniają znaczenia.
Niezależne producer_chain_gpu_link_verified kolektora przechodzi dopiero po
pełnej kontroli GPU/SL. Kamera porównuje canonical position dokładnie, bez
epsilon; dawne inverse błędy i limity są wyłącznie diagnostyką. Odrzucenia
zachowują składowe i NaN/null. Geometry_depth i post mask nadal opisują późny
snapshot, a RGB po DLSS jest temporalne; żaden nowy bit nie dowodzi ich
pixel-exact zgodności z wcześniejszym wejściem. Nie promujemy broni/nieznanych
materiałów do maski, nie zmieniamy obrazu ani zakresu źródeł NPC.

Shader census zeruje Shaders.h, journal kopiuje hash tylko przy znanym has bit.
Null znaczy brak dowodu etapu. Nowy shader_hash_known_mask wypełnia dawny
padding API8 event (offset156,sizeof160); static_assert chroni legacy stride.
Sufiks rg_camera_depth jest kopiowany przez dotychczasowy capacity wrapper.
Budżety CPU/GPU i dotychczasowe zasoby pozostają; brak nowych shaderów lub
komend GPU. JSON38, camera API9, skinning10/mask6/owner1 bez zmian.

Review wykrył i skorygował dwie luki: nowe świadectwo nie może zmieniać znaczenia
starego gpu_link_verified; nowe reason musi być finalizowane również przy
wcześniejszych wyjściach Map/marker/extent/overflow. Ponowny review nie znalazł
nowych blokujących problemów; NaN aggregate również poprawiono do null.

Weryfikacja0.32: Debug i Release MSVC/CMake exit0. Jednorazowy harness wykonał
rzeczywiste funkcje VerifyCameraPosition/VerifyCaptureCameras/verifyDepthDomains
oraz Metadata.35 zapisanych pozycji exact (stare kryterium odrzucało2), wszystkie
7 pełnych ścieżek kamery z ostatnich F8 i oba rozdzielone świadectwa — PASS.
Granice int32/int24 i niezależna konwersja SSE zgodne. Zmiana1ULP każdej osi,
NaN oraz16 brakujących/nieprawidłowych dowodów głębi są odrzucane. Sprawdzono
4 przyczyny terminalne Map/marker/extent/overflow. Struktury starego API mają
identyczne offsety wszystkich pól i stride event160; tablica rg_host niezmieniona.
Strict JSON38 potwierdził null absent/unknown VS/PS oraz null agregatu NaN,
legacy flagsfalse przy independent chaintrue i jawne etapy obu obrazów.
Review i rereview bez dalszych blokujących usterek. Odpowiednie stałe/tolerancje,
pełne porównania, graf/frame/view i marker/fence pozostają zachowane.

ZIP0.32.0:806099B, SHA256
504fb553e578561e96a095570be4e701d2a8e21dac979744d29aae539a584295.
CRC, allowlist6 plików, zgodność wszystkich plików ZIP z Release i źródłowym
manifestem — PASS. Załadowany eksport hosta potwierdził ABI2/cvdc.36/camera9,
skinning10/mask6 i odrzucenie ABI1. Warnings C4996 u8path pozostają upstream;
harness miał wyłącznie lokalne ostrzeżenia shadowing fixture. Nie testowano
nowego DLL w grze. Reanaliza starych F8 nie jest odbiorem nowej wersji runtime.
Usunięto tymczasowy harness, backup i poprzedni ZIP po weryfikacji nowej paczki;
nie zmieniano instalacji gry ani danych użytkownika. Crash BufferRef nie jest
objęty tym zakresem ani uznany za naprawiony.

## Odbiór runtime 0.32.0 — F8 z 2026-11-23 01:10

Dwa nowe complete=true/JSON38:01:10:03 (30588684-3986-4FBB-A782-E5A79FDDDDFE)
i01:10:07 (18290889-ED5B-4B0A-8EA5-F41964243EC4), oba z pistoletem widocznym w RGB.
producer_chain_verified i camera producer_chain_gpu_link_verified true,
reason0; relation1, legacy correction_verified/gpu_link_verified true.
Input/replay/tag różnice0, producer invalid0; weapon_input_pixels52445/51007.
GPU_origin_exact=true, wszystkie XYZ errors0. Błąd inverse0.0001220703125m/0
pozostał wyłącznie diagnostyką. GPU projekcja, SL i pełny łańcuch depth verified.

Sprawdzono strict JSON capture i rigs, rozmiary/formaty wszystkich DDS,
rzeczywistą mapę różnic versus input i saved depth (wszystkie bity),1004 stałe.
Znane maski shaderów odpowiadają hashowi; nieznany/brakujący PS i VS mają null.
477/488 wpisów ma wyłącznie VS; błąd śmieciowego PS hasha nie powrócił.
62/62 i109/109 próbek GPU, collection_incomplete=false, conflicts0,
widoczne ID16/24. Nie deklaruje to kompletności wszystkich materiałów/kości.

Ta próba potwierdza runtime nowej kontroli pozycji i poprawionego eksportu,
ale nie wykonuje rozdzielonej gałęzi relation2 z karabinem/optyką — do jej
odbioru potrzebne są odpowiednie nowe F8. Ostatni log ma normalny unload01:11:44.
RGB/depth nie zawiera audio, więc przechwycenia nie rozstrzygają braku SFX
ani osobnej awarii BufferRef. Nie zmieniono kodu ani źródłowych danych.

## Odbiór runtime 0.32.0 — optyka, 2026-11-23 01:23

Trzy nowe F8 complete=true/JSON38:01:23:35/38/50. Ogląd RGB potwierdził
karabin z optyką we wszystkich trzech, w ostatnim inny układ broni/celownika.
Kamera GPU/SL oraz canonical origin exact są verified, błędy XYZ0.
producer_chain_verified i producer_chain_gpu_link_verified true, chain_reason0;
replay_differences/tag_differences/producer_invalid_pixels0. Stany/stałe/
pixel mapping również verified. Relation2 i legacy correction/gpu_linkfalse
pozostają jawne; input kontra późniejsze geometry różni2523/2493/1874 piksele.
Mapa DDS jest dokładnie równa porównaniu wszystkich słów obu zapisanych obrazów.
Są to różne punkty odczytu, nie awaria replay ani fałszywy pozytywny legacy dowód.

Sprawdzono wszystkie rozmiary/formaty DDS, strict capture/rig JSON oraz maski
obecności hashy (nieznane/nieobecne pola null). Próbki GPU29/29,30/30,125/125,
bez collection_incomplete i konfliktów checks; world/source/draw flags verified.
Widoczne ID22/22/16 nie oznaczają kompletnego szkieletu każdego widocznego NPC.
Łącznie z dwoma F8 z pistoletem potwierdza to zakres poprawek0.32 w runtime,
w tym rozdzieloną gałąź optyki. Nie rozszerza tego na wszystkie stany gry,
materiały ani pełną stabilność; osobna przyczyna BufferRef nadal nieustalona.

Użytkownik zgłosił samodzielne rozwiązanie problemu dźwięku. Nie podał sposobu
ani przyczyny; nie przypisujemy rozwiązania naszej paczce ani nie wnioskujemy
na tej podstawie winy/niewinności hooków. Bez nowych zmian kodu i buildu.

## Decyzja użytkownika — odłożenie diagnostyki crasha

Użytkownik zdecydował na razie pozostawić bez dalszych prac awarię analizowaną
w konkretnej sytuacji na trasie/misji Motorbreath. Nie traktujemy jej obecnie
jako blokady domknięcia PoC. Nie przygotowujemy proponowanej paczki REDGraph-only,
nowych hooków diagnostycznych ani kolejnych prób izolacji. Dotychczasowe raporty
pozostają materiałem diagnostycznym, bez rozstrzygnięcia przyczyny i bez deklaracji
naprawy lub potwierdzonej winy moda. Następny zakres to obsługa użytkowa kolektora.

## 0.33.0 — komunikaty kolektora przy prezentacji

Kolektor używa tej samej paczki źródeł i zweryfikowanego buildu cvdc.36. Tekst
statusu i wskaźnik `REC` przekazuje do istniejącego companion draw dla
audytowanego `m_present`, z ograniczeniem zakresu do `CRenderNode_RenderFinal2D`.
Pre i post RGB zachowują wcześniejsze węzły readbacku. Rejestrację towarzyszącego
przebiegu potwierdzono przy uruchomieniu 2.5. Próba podczas faktycznego
przechwycenia ma potwierdzić widoczność komunikatów na ekranie i ich brak
w obu RGB. Kamera API9, skinning API10, mask API6 i owner API1 są używane
przez oba tryby. Pełny eksport dziennika `ModifyDepth` należy do diagnostyki.

## 0.34.0 / cvdc.37 — niezależne okna przechwycenia

Kolektor używa rozszerzenia na końcu `rg_host` z osobnym wyborem maski,
dowodu kamery, obserwacji projekcji Streamline, wejścia DLSS, audytu producenta
i dziennika. Dotychczasowy `mask_arm` włącza wszystkie wcześniej powiązane
obserwacje. ABI identyfikacji buildu pozostaje 2, camera API ma wersję 10,
mask API 6, skinning API 10, owner API 1. Baza upstream i SDK są przypięte
jak w cvdc.36.

Audyt producenta korzysta z odrębnych metadanych odczytu wejścia. Może
sprawdzać powiązanie z kamerą i rzeczywistym wejściem DLSS bez dziennika.
Diagnostyka samego dziennika identyfikuje zasób bez uruchamiania pełnego
replay. Gdy brakuje potwierdzonego punktu wejściowego producenta, relacja
zdarzeń do obu punktów odczytu pozostaje nieznana. Tryb RGB korzysta
z markerów i fence swoich kopii bez uzbrojenia obserwatorów maski i NPC.

JSON40 zapisuje faktycznie wykonane kopie i wybrane wyniki. Odbiór
w Cyberpunku 2.5 obejmuje działanie menu oraz porównanie wybranych opcji,
zapisanych plików i etapów odnotowanych w logu dla F8 i F10.

### Próby użytkownika w grze 2.5 — 2026-11-25

Sprawdzono log kolektora i siedem ukończonych pakietów 0.34.0/JSON40 z hostem
cvdc.37 z godz. 10:21–10:24. Manifesty odpowiadały zawartości wszystkich
katalogów. Żaden pakiet nie miał dodatkowego pliku ani brakującego odsyłacza.

- Samo RGB po DLSS o 10:23:07 zapisało jeden DDS i manifest. Log wykazał
  jedną kopię obrazu (`0x4`), bez maski, skinningu i próby wstępnej.
- Sama maska po DLSS o 10:21:18 i 10:23:18 zapisała maskę i manifest.
  Odczytano pomocniczą głębię w obu domenach (`0x1A` z maską natywną)
  bez zapisu jej DDS. Manifesty wykazały 4 i 11 widocznych etykiet.
- Samo 3D o 10:21:45 i 10:23:28 zapisało wyłącznie manifest z 1467 i 1202
  dostępnymi pozycjami świata oraz kamerą w statusie `gpu_verified`.
  Eksport 2D, projekcja keypointów i eksport rigów były wyłączone.
- Seria F10 z interwałem 5 s zapisała dwa pakiety z wybranymi RGB i głębią
  po DLSS, adnotacjami 2D oraz surową pozą i rigami. Pakiety zawierały
  odpowiednio 1212 i 402 dostępne punkty 2D oraz 21 i 17 plików rigów.
  Brak plików niewybranych masek i obrazów natywnych. Log serii wykazał
  2 zapisy, 0 pominiętych terminów i 0 błędów.

Materiał potwierdza dobór plików dla tych zestawów. Nie obejmuje
samodzielnej diagnostyki surowej pozy, wspólnego eksportu 2D i 3D w jednym
zrzucie ani osobnego dowodu obsługi klawisza F9. Współrzędnych nie oceniano
wizualnie względem obrazów.

### Zbiorczy audyt shaderów maski NPC — 2026-11-25

Przejrzano 476 manifestów. Szczegółowe raporty masek były dostępne w 469
starszych zrzutach, w tym 355 z wersji 0.33.1. Siedem zrzutów 0.34.0 nie
zawierało pełnych pominięć. Próbki obejmują 4873 pominięcia z powodu
nieaudytowanego shadera (104 pary) i 2778 z powodu geometrii lub topologii
(48 par). Liczba wpisów obejmuje powtórzenia drawów w wielu klatkach.

Do kontroli cache przekazano pary z obydwu kategorii z co najmniej jednym
wpisem spełniającym widoczne w raporcie wymagania PSO. Zastosowano
dotychczasowe reguły dla stanu głębi, próbkowania i rasteryzacji, bez
blendingu i operacji logicznych. Dopuszczono stencil wyłączony albo
z testem ALWAYS. Zapis PSO nie rozstrzyga wszystkich kontroli runtime,
w tym dodatkowych etapów geometrii, rzeczywistych wiązań i kolejności grafu.

Zostało 4565 wpisów i 93 pary. Odnaleziono wszystkie 121 niezerowych
identyfikatorów w cache o sumach SHA-256 identycznych jak w manifeście hosta.
Każdy identyfikator miał jeden unikalny kontener, a Windows SDK DXC 10.0.26100.0
potwierdził jego hash i etap. Sprawdzono użycie zasobów i instrukcji DXIL,
flagi wczesnej głębi, wyjścia rastrowe oraz obecność discard i operacji wave.
Robocze kontenery usunięto. Katalog 93 par i przykłady drawów są w lokalnym
pliku `shader-mask-audit-2026-11-25.csv`. Poniższe zestawienie podaje wynik
kwalifikacji par.

| Wynik kwalifikacji | Pary | Pominięcia po filtrze PSO |
| --- | ---: | ---: |
| Do typowej próby w grze | 74 | 2948 |
| Osobna próba z operacjami wave | 13 | 899 |
| Wymuszona wczesna głębia, poza obecną metodą | 4 | 51 |
| Zerowy identyfikator PS, etap nierozstrzygnięty | 2 | 667 |

Z 74 kandydatów 39 nie używa discard, a 35 używa discard. Żaden nie zapisuje
SV_Depth. Obejmują 1295 z 4873 historycznych wpisów o nieaudytowanym shaderze
oraz 1653 wpisy o geometrii lub topologii. Są to zgłoszone pominięcia dla
kandydatów, bez prognozy odzyskania pikseli. Deduplicacja daje 46 nowych
hashy VS i 25 nowych hashy PS. Ich niezależne dopisanie do obecnych list
spowodowałoby również dopuszczenie innych kombinacji. Próba powinna
ograniczyć dopuszczenie do jawnie wybranych par VS/PS. Kontrole runtime
pozostają wymagane. Pominięcia z powodu blendingu i UAV pozostają poza próbą.

Proponowana kolejność odbioru w 2.5:

1. Grupa bez discard. Odtworzyć scenę płaszcza z 01:56:46 i scenę z wieloma
   NPC z okolic 02:11:01. Zacząć od par PS `4dd39bcd…`, `e5c3f550…`
   i `37efcfbe…` z odpowiadającymi im wierszami katalogu. Porównać RGB
   i obie maski przy zbliżonym kadrze, z przysłoniętą częścią ubrania.
2. Grupa discard. Odtworzyć wnętrze z 02:04:21 i sprawdzić wycięcia
   materiałów, zaczynając od par z PS `200a59d3…` i `7fcd100a…`.
   Zachować oryginalne wycięcia i sprawdzić brak etykiet na tle.
3. Osobno zbadać wave, zaczynając od pary `c776e904…` / `c4bb7fcc…`.
   Odtworzyć scenę przy dwóch kadrach lub poziomach zasłonięcia. Sprawdzić,
   czy wybór gałęzi przez shader nie zmienia pokrycia w replayu.

Przy każdej próbie włączyć szczegółową diagnostykę masek, zapisać oba RGB
i obie maski oraz potwierdzić w danych renderera, że badana para wystąpiła.
Ocenić odzyskane fragmenty i liczbę pominięć wraz z regresją zasłonięć,
wycięć i włosów. Brak wpisu pominięcia bez dowodu obecności drawu
nie jest potwierdzeniem. Zapisane dane nie dowodzą pokrycia wszystkich
ubrań, wariantów LOD ani profili renderowania. W tym etapie nie zmieniano
list shaderów, DLL ani instalacji gry.

## 0.34.1 / cvdc.38 — audytowane pary GBuffer w masce NPC

Lista rozszerza dopuszczenie o 71 dokładnych par VS/PS z raportu historycznych
drawów, ponownego audytu DXC obu etapów i powiązania z rekordem
`CompiledTechnique` GBuffer w cache gry 2.5. Są to 39 par zwykłych i 32
z `discard`. Trzy pary z audytu zakwalifikowane w cache wyłącznie jako
depth prepass pozostają poza rozszerzeniem. Osobnej próby wymagają przebiegi
z operacjami wave, w tym `silverhand_overlay_blendable`. Wykluczono również
wczesną głębię, efekty uboczne i nierozstrzygnięty etap PS. Źródła i wyniki
powiązań opisuje katalog odzieży (`reports/clothing-2.5/README.md`).

Host dopasowuje jednocześnie pełne hashe VS i PS z nowej listy. Dotychczasowa
ścieżka kwalifikacji pozostaje dostępna. Kwalifikacja pary nadal podlega
kontrolom PSO, grafu, właściciela i wiązań. Oryginalne shadery zachowują
`discard`. ABI buildu 2, mask API 6, owner API 1, skinning API 10, camera
API 10 i schemat JSON40 pozostają zgodne. Manifest hosta rejestruje liczbę
par i sumę znormalizowanej listy. W paczce są jedynie identyfikatory, bez
bytecode gry ani bazy katalogu.

Wśród trzech przypadków z badania materiałów dopuszczono `device_diode`
(świecące oczy Maelstromu) oraz `metal_base_blendable` (Silverhand).
Próba w grze powinna wykazać obecność konkretnej pary w zapisie drawów,
zmianę pokrycia obu masek i zachowanie wycięć oraz zasłonięć.

Weryfikacja offline obejmowała ponowny odczyt 121 shaderów przez DXC, próbę
kwalifikacji wszystkich 71 par, 4596 prób nieaudytowanych kombinacji oraz
kontrole dotychczasowej ścieżki, PSO, stencil i blendingu. Kompilacja Release
przeszła bez zmian flag, a Debug z lokalnym `/Z7` po błędzie MSVC C1902.
Sprawdzono CRC ZIP-a, obie wersje z eksportów DLL oraz zgodność DLL
z artefaktami Release. ZIP ma 835637 B, SHA-256
`b14fd138ecea3fc315efaf344a71f0ad2724b74c04499556f8e8836939fc2f1b`.
Gry nie uruchamiano.

## 0.34.2 / cvdc.39 — osobne grupy renderowania postaci

Połączono 46 lokalnych spisów wiązań PSO z katalogiem skompilowanych technik
gry 2.5 i historycznymi diagnostykami drawów. Do sprawdzenia wybrano 256
par nieprzechodzących dotychczasowej kontroli hashy, powiązanych przez nazwę
materiału lub ścieżkę siatki z włosami, twarzą, wszczepami lub ubraniami.
Kategorie mogą się pokrywać, a nazwy są wskazówką do audytu. Wiązania PSO
z census obejmują całą scenę i same nie wskazują właściciela drawu.

Katalog zawiera 272 różne pary z przebiegów włosów typu solid, w tym
warianty `hair_blendable`, `hair_hideable`, `hair_proxy`,
`hair_cyberspace` i `blackwall_blendable_hair`. Przed zmianą 7 par
przechodziło kontrolę hashy. Wśród dodatkowych par z dowodami użycia
zidentyfikowano 9 par włosów typu solid. DXC potwierdził hashe i etapy
wszystkich dziewięciu. Wydanie dodaje trzy pary
`renderstage_hair_gbuffer_velbuff_solid` z historycznym powiązaniem z
siatkami oraz z pixel shaderami, dla których już obsługujemy test stencil.

| VS | PS | Przykład historycznej siatki |
| --- | --- | --- |
| `d0ab3477845a55acdaefeb0930e7fab0` | `476a23ff00ebac8fdb2db7ce1d155e6c` | włosy pod czepkiem lub chustą |
| `e836b2a7f9908ff45094eaada4549e62` | `476a23ff00ebac8fdb2db7ce1d155e6c` | włosy Henry’ego, futro rękawa kurtki |
| `e836b2a7f9908ff45094eaada4549e62` | `585859169ff0ed523277312dce1decad` | włosy Henry’ego |

Oryginalny PS zachowuje `discard` i wyjście głębi. Test EQUAL używa
istniejącej ścieżki kopiowania stencil. Host nadal wymaga EQUAL z przodu
i z tyłu, stencil bez modyfikacji i pozostałych kontroli grafu, wiązań,
PSO oraz właściciela. Sześć pozostałych par solid ma inny PS. Wśród nich
są pary z historycznym niestandardowym stencil, w tym `hair_blendable`
i włosy Placide'a. Potrzebują potwierdzenia stanu i źródła stencil przy
konkretnym drawu. Wersja nie rozszerza wyjątków stencil o nowe PS.

| Grupa | Zaobserwowane powiązanie | Ograniczenie maski |
| --- | --- | --- |
| `Hair_Opaque` | solid, akumulacja alpha i blending koloru włosów | Odtwarzane są wybrane pary solid. Akumulacja obejmuje shadery zapisujące do UAV, a blending wymaga osobnego uzgodnienia pokrycia. |
| `Transparents`, `HologramDepth_and_Distortion` | cienie oczu, szklane osłony twarzy, okulary i części wszczepów | Zapisane przykłady obejmują blending i efekty uboczne UAV. |
| `PostGBufferOverrides` i przebiegi `post_gbuffer` | naklejki, materiały emisyjne i warianty na wszczepach lub ubraniach | Sam wpis w tej grupie nie dowodzi pokrycia sylwetki. Zaobserwowane warianty obejmują blending oraz zapis wektorów ruchu. |
| `depth_prepass`, `velocitybuffer` | m.in. kurtka robotnika, rękawice, cybernetyczne przedramię oraz okulary | To wcześniejsze lub pomocnicze przebiegi. Dołączenie ich do maski wymaga oddzielnego dowodu zgodności z końcową geometrią i głębią. |

W spisie `graph-003-shaders.txt` z 2 grudnia para `e836b2a7…` /
`476a23ff…` była widoczna w `Hair_Opaque`. Zrzut z 08:48:25 nie
zawierał diagnostyki właściciela drawu. Przypisanie tej pary do żółtych
włosów i poprawa pokrycia czekają na próbę z diagnostyką masek.
ABI i schemat JSON zachowano.

Próba offline sprawdziła dopuszczenie trzech par w stanie stencil EQUAL,
odrzucenie zapisu stencil, blendingu i krzyżowej kombinacji VS/PS.
Release zbudował oba DLL w jednym grafie CMake. Zweryfikowano wersje w
eksportach DLL, CRC ZIP-a i sumy obu grup listy. ZIP ma 835784 B, SHA-256
`248a930f466720f537a3d444adcea203a890d0f7543cc2a56e3d5de3c54a05aa`.
Gry nie uruchamiano.

## 0.35.0 / cvdc.40 — hurtowy audyt cache i diagnostyka maski

Z obu przypiętych cache Cyberpunka 2.5 odczytano spis 21015 kontenerów.
DXC 10.0.26100.0 zweryfikował wszystkie 4388 unikalnych VS i 3350 PS pod
względem hasha, etapu, flag, zasobów, wejść i wyjść oraz używanych operacji.
Pozostałe etapy, w tym 629 CS i 78 bibliotek, są poza zakresem replayu.
Z tabeli `CompiledTechnique` odczytano 20716 rekordów, w tym 2729 z zerowym
odwołaniem do PS. Pozostałe wskazały 13017 unikalnych par VS/PS.

| Rozstrzygnięcie dla par VS/PS | Liczba |
| --- | ---: |
| Zakwalifikowane zwykłe przebiegi GBuffer | 3193 |
| Zakwalifikowane przebiegi włosów solid | 18 |
| Tylko przebiegi poza zakresem maski | 7504 |
| Para współdzielona z przebiegiem poza wybraną rodziną | 187 |
| Zapisy do zasobów lub inne efekty uboczne | 244 |
| Operacje wave lub quad | 1226 |
| Operacje poza listą odczytów i obliczeń albo brak zapisu wyjścia | 359 |
| Niezweryfikowane wyjście głębi PS | 286 |

Wyniki pokazują pierwszą decyzję kwalifikacji. Filtr uwzględnia też
wczesną głębię, dynamiczne wiązania, nietypowe semantyki i nieznane
flagi. Automatyczna kwalifikacja wymaga dokładnej pary z GBuffer albo
solid hair. Zachowuje zwykły `discard`. Dodatkowe przypadki wyjścia głębi
są ograniczone do dwóch wcześniej audytowanych PS włosów. Nie rozszerzono
wyjątku stencil EQUAL. Par współdzielonych z innymi rodzinami nie
kwalifikujemy tą metodą, dopóki sam identyfikator pary nie odróżnia ich
użycia w przebiegu maski.

Wersja dodaje wszystkie 3211 zakwalifikowanych par do
`mask_cache_250.inc`. Obejmuje to 3068 nowych względem 0.34.2 i
wszystkie dziesięć z audytu 5 grudnia (`reports/maski-2026-12-05/raport.md`).
Dotychczasowe listy i właściwości ich wpisów są zachowane. Dla par
nowo dopuszczanych host porównuje przed utworzeniem replay PSO zarówno
hashe DXIL, jak i SHA-256 pełnych kontenerów. Obowiązują dotychczasowe
kontrole właściciela, zasobów, stanu PSO i grafu. Nowe pary wymagają też
potwierdzonej listy trójkątów i wyłączonej predykacji. Zachowano budżet
64 MiB odtwarzanych PSO i bytecode oraz osobny budżet GPU. Zakwalifikowane
1847 kontenerów mają łącznie 17750182 B. Dystrybuowane są hashe i flagi,
bez kontenerów gry. Manifest przypina sumy obu list.

**Mask and draw-owner details** w JSON41 udostępnia `replays`, istniejące
`omissions` oraz `omissions_by_reason`. Udany wpis zawiera ID drawu
i siatki, etykietę NPC, zakres instancji, hashe VS/PS, kwalifikację
`cache_pair`, `observed_pair` lub `legacy_stage_lists`, flagi PS
i informację o kopiowaniu stencil. Wpis potwierdza nagranie drawu
i merge w zatwierdzonym grafie przechwyconej klatki. Dane pikseli maski
pozostają wynikiem resolve i nie są przypisywane poszczególnym wpisom.
Brak powiązania geometrii z właścicielem może wykluczyć ją przed replayem
i jest obserwowany przez istniejącą diagnostykę właścicieli.

Listy diagnostyczne mieszczą po 4096 zakresów. Liczniki powodów zachowują
także pominięcia poza limitem listy. Zaznaczamy ucięcie każdej listy.
Pamięć obu kopii mieści się w budżecie CPU diagnostyki. Mask API7 dodaje
jedną funkcję na końcu `rg_host`, która kopiuje oba zestawy pod jednym
lockiem po fence tej klatki. ABI identyfikacji buildu pozostaje 2.
Oryginalny prefiks API i rozmiar starych struktur masek zachowano.

Weryfikacja offline potwierdziła dopuszczenie rzeczywistej pary z cache,
odrzucenie zmienionego bytecode, blendingu i dodatkowego etapu geometrii,
kontrolę klatki i pojemności diagnostyki oraz zapis poprawnego JSON.
Release zbudował oba DLL w jednym grafie CMake. Zweryfikowano wersje
eksportów DLL, CRC ZIP-a i sumy obu wygenerowanych list. ZIP ma 960062 B,
SHA-256 `969471daf2fcddf163073bb8b13507ad8c50b6ddce92a80a38a785ac8a128761`.
Gry nie uruchamiano.

## 0.36.0 / cvdc.41 — diagnostyka oryginalnego renderowania

Wydanie testowe dodaje `renderer_id_probe` w JSON42 pod opcją **Mask and
draw-owner details**. Sekcja rejestruje obserwowane wywołania oryginalnego
renderera głównego widoku przed filtrowaniem przez replay maski, również gdy
właściciel lub para VS/PS są nieznani. `draw_id` łączy wpisy z dotychczasową
diagnostyką. Pozycja w grafie pochodzi wyłącznie z jednoznacznego węzła w
łańcuchu submission typu 1. Brak danych ma wartość `null`.

Formaty zadeklarowane przez PSO mają osobne pola od celów RTV i DSV
zaobserwowanych przy wiązaniu. Opis PSO wymaga zgodności kontekstu gry
z obserwowanym stanem listy. Ślad obejmuje deskryptory utworzone i skopiowane
przez znane metody D3D12, bez poświadczenia cyklu życia stert. ID zasobu
nadane prywatnym polem obiektu służy wyłącznie do korelacji w sesji.
Ślad zapisuje metadane. Nie odczytuje pikseli z kandydatów na bufor ID i nie
modyfikuje renderowanych obrazów. `reed_meshes_session_counts` obserwuje
dwie siatki w znanych drogach tworzenia proxy. Liczniki dotyczą sesji,
więc same nie dowodzą obecności siatki w finalnym kadrze.

Ślad ma limit 4096 drawów. `dropped_draws` ujawnia ucięcie, a
`descriptor_tracking_limited` sygnalizuje ograniczenie rejestru deskryptorów.
Kopie śladu i danych grafu mieszczą się w 8 MiB. Typy i funkcję dopisano na
końcu istniejącego API. Wersja rozszerzenia to 1, build ABI 2, mask API 7,
camera API 10 i skinning API 10. Użycie śladu nie zmienia mechanizmu tworzenia
masek ani wyboru pozy.

Release i osobna konfiguracja Debug z symbolami w plikach obiektowych przeszły
kompilację. Próba WARP sprawdziła podpięcie i odpięcie metod urządzenia,
kopiowanie i ponowne użycie deskryptorów, obie formy wiązania RTV, izolację
klatki, limit śladu i brakujące powiązania. Sprawdzono składnię JSON i
eksporty wersji obu DLL. ZIP ma 970048 B i SHA-256
`46a4885236f03997b43becc1a4ac1491196558d73d69b9a9107f4ed2456f0aba`.
Próba renderera gry pozostaje do wykonania.

### Próba w grze

1. Zainstaluj paczkę 0.36.0 w Vortexie i sprawdź, czy obydwa DLL pochodzą z niej.
2. Włącz **Mask and draw-owner details**, **Post-DLSS RGB** i **Post-DLSS
   NPC mask**. Do próby łączenia maski z pozą włącz też keypointy 2D i 3D.
3. Wykonaj ręczne zrzuty kierowcy w kurtce, Solomona Reeda w płaszczu i
   najlepiej dwóch NPC, z których jeden jest częściowo zasłonięty. Domyślny
   skrót pojedynczego zrzutu to F8.
4. W `capture.json` sprawdź wersję `0.36.0`, schemat `42` i sekcję
   `renderer_id_probe` z pasującym `host_frame` oraz polem `recorded_draws`.
   Jeden dodatkowy zrzut po wyłączeniu **Mask and draw-owner details**
   pozwoli potwierdzić, że sekcja pojawia się wyłącznie na żądanie.

Próbę zapisu ID w oryginalnym przebiegu GBuffer opisano w sekcji
[0.36.2](#0362--cvdc43--eksperymentalne-id-w-gbuffer).

## 0.36.1 / cvdc.42 — odczyt tekstury t0 przebiegu włosów

Ślad z wersji 0.36.0 wykazał, że pełnoekranowy przebieg włosów zapisuje
`R32_UINT` przez przetworzenie pierwszego kanału tekstury `t0`. Wersja 0.36.1
próbuje odczytać właśnie tę teksturę przy oryginalnym drawie w głównym widoku.
Próba działa tylko przy włączonym **Mask and draw-owner details**. Wynik stanowi
materiał do ustalenia znaczenia wartości, a maska nadal pochodzi z replayu.

Host sprawdza oryginalną parę VS/PS z audytu 2.5 i jednoznaczny węzeł
`CRenderNode_HairFullscreenPass` w grafie submission typu 1. Odczytuje
`t0` przez aktualny graphics root i ten sam shader-visible heap, weryfikuje
widok skalarny i znany stan NPSR, a następnie zapisuje bity wartości
z `Texture2D<float>.Load` do prywatnego `R32_UINT`. Źródło pozostaje w stanie
gry. Compute przywraca obserwowane wiązania i PSO. Budżet diagnostyki wynosi
32 MiB i obejmuje prywatną teksturę, kopiowanie do odczytu, znacznik i stertę.
Zasoby są zwalniane przez retire także po anulowaniu. Pełny dowód wymaga
fence, potwierdzenia stanu/submission i znacznika dla tej klatki i drawu.
Druga obserwacja tego samego producenta w klatce unieważnia odczyt.

Pomyślny wynik trafia atomowo do `pre_dlss/hair_fullscreen_t0.dds`, nawet
jeśli użytkownik nie eksportuje natywnej głębi. `renderer_hair_source`
w JSON43 zawiera status, przyczynę braku, formaty, `host_frame`, `draw_id`,
relację tożsamości zasobu z natywną głębią oraz liczbę zgodnych bitowo pikseli
w porównaniu z jej snapshotem. Natywna głębia w kolektorze jest pobierana
w późniejszym punkcie. Rozbieżność zawartości sama nie rozstrzyga, czy jest
to inny zasób. Brak lub niespełniony warunek odczytu zostawia dotychczasowe
pliki i status diagnostyki `partial`. Rozszerzenie dopisano na końcu
`rg_host`, bez zmiany ABI buildu, mask API, camera API i skinning API.

Release i Debug zbudowały oba DLL. WARP potwierdził zgodność bitów i wierszy
odczytu oraz odrzucanie braku fence, niepotwierdzonego submission, złego
znacznika i niejednoznacznego drawu. Sprawdzono JSON dla dostępnego i
brakującego pliku oraz zawartość ZIP. ZIP ma 974481 B i SHA-256
`4accf435431cb4d2bad8281440a39b32242bffe04aac7a270f5df81cb828d782`.
Gry nie uruchamiano.

### Próba tekstury t0 w grze

W Vortexie włącz wydanie 0.36.1 z REDGraph cvdc.42. W ustawieniach kolektora
włącz **Mask and draw-owner details**, **Post-DLSS RGB** i **Post-DLSS NPC
mask**. Zrób ręczny zrzut F8 w normalnej rozgrywce z dobrze widoczną postacią.
Jeden NPC wystarczy do pierwszego sprawdzenia, czy zasób odpowiada głębi.
Druga osoba i podobny materiał są potrzebne później, jeśli wartości wykażą
informację o instancji, którą trzeba sprawdzić w obecności dwóch właścicieli.
Sprawdź `renderer_hair_source.status` i pole `texture_path` w `capture.json`.
Dla `unavailable` zachowaj manifest z polem `reason`.

## 0.36.2 / cvdc.43 — eksperymentalne ID w GBuffer

**Experimental renderer ID (native)** domyślnie pozostaje wyłączony.
Żądanie otwiera okno właścicieli tylko dla potrzebnej klatki głównego
widoku. Dla zweryfikowanego rysowania indeksowanego, w grupach
`GBuffer_Solid`, `GBuffer_Discard` i ich wariantach z wektorami ruchu,
host dopisuje prywatny cel `R32_UINT` do oryginalnego potoku. Kopiuje
deskryptory RTV i DSV przy ich wiązaniu i używa tych samych kopii przy
przywracaniu. D3D12 wykonuje oryginalne wywołanie raz. Etykieta trafia do
VS z osobnego strumienia per instancja, a do PS przez płaską interpolację.
Oryginalne zasoby, wyjścia i operacje shaderów pozostają wiązane podczas drawu.

Warianty przygotowuje osobny wątek z bytecode dostępnego przy utworzeniu PSO
gry. Prototyp dopuszcza zweryfikowaną strukturę DXIL i stan potoku,
w tym prosty `discard`. Warianty z operacjami wave, UAV, wymuszoną wczesną
głębią albo wyjściem głębi z PS pozostają poza próbą. Dotyczy to części
materiałów, w tym badanego wariantu kurtki Reyesa z wave. Host przyjmuje
pasującą parę DXC obok REDGraph lub z zarejestrowanego Windows SDK
`10.0.26100.0` x64. Paczka zawiera dwa DLL moda wraz z licencjami
i manifestem. Kompilator i przetworzone shadery gry są dostępne lokalnie.

Pamięć opisów wariantów ma limit 1024 wpisów i 48 MiB. Zasoby jednego
odczytu mieszczą się w 96 MiB wraz z wyrównaniem, stertami deskryptorów
i buforem etykiet. Pula deskryptorów obejmuje 512 wiązań na klatkę.
Gotowe zasoby wracają do użycia po zgodnym markerze i fence. Przy
anulowaniu host zwalnia je przez `retire`. Brak gotowego wariantu,
znanego stanu lub miejsca zachowuje oryginalne wykonanie gry i trafia
do liczników lub statusu próby. Kopię ID porządkuje łańcuch submission
typu 1. Odczyt weryfikuje osobne markery czyszczenia i kopiowania,
powiązane z tą samą klatką. Niekompletny odczyt nagranej kopii odrzuca zrzut.

JSON44 dodaje `native_renderer_id` oraz oddzielny plik
`pre_dlss/npc_renderer_id.dds`. Etykiety dodatnie mapują się do
sesyjnych ID NPC. Zero oznacza wyczyszczony piksel albo rozpoznanego
właściciela spoza listy kandydatów. `UINT32_MAX` oznacza brak
potwierdzonego właściciela w znakowanym przebiegu. Pominięte przebiegi
mogą pozostawić wcześniejsze etykiety. Zakres całego wyniku jest
częściowy, także gdy licznik pikseli nieznanych wynosi zero. Klasyczne
maski i adnotacje pozy dalej używają własnej selekcji widoczności.
Nowe funkcje dopisano na końcu `rg_host`, zachowując istniejący prefiks.

Weryfikacja poza grą objęła 11 rzeczywistych par ze śladu klatki 13:32:45.
Siedem par utworzyło warianty PSO w WARP. Cztery odrzucono z powodu
operacji wave lub wyjścia głębi w trybie sample frequency. Syntetyczny
test WARP zwrócił 32 oczekiwane etykiety, w tym dla dwóch właścicieli
w jednym drawie oraz przypadków zasłonięcia, discard i stencil.
W tym samym teście oryginalne wyjścia koloru i obie płaszczyzny DSV
były zgodne bitowo z próbą kontrolną. Sprawdzono też odczyt z markerami,
ponowne użycie zasobów, odrzucenie braku czyszczenia i obsługę pominiętej
klatki. Obie konfiguracje zbudowały dwa DLL. Sprawdzono zawartość i CRC
paczki Release. Próba w grze pozostaje otwarta.

### Próba ID w grze

1. W Vortexie włącz aktualną paczkę kolektora i sprawdź, czy oba DLL pochodzą z niej.
2. Włącz **Experimental renderer ID (native)** i **Native RGB**.
   Wyłącz klasyczne maski, keypointy oraz pozostałą diagnostykę, aby
   odizolować nową ścieżkę.
3. Zrób F8 przy widocznych NPC, najlepiej w ujęciu częściowo zasłoniętym
   przez otoczenie. Przy `variants_pending` zrób następny zrzut w tej
   samej scenie po przygotowaniu wariantów.
4. Zachowaj `capture.json` i cały katalog próbki. Gdy plik ID jest
   dostępny, porównaj go z natywnym RGB tej klatki. Dla
   `compiler_unavailable` sprawdź dostępność lokalnego DXC.

## 0.36.3 / cvdc.44 — diagnostyka pominięć ID renderera

Po próbie 0.36.2 (`reports/maski-2026-12-07/proba-0362.md`) opcja
**Experimental renderer ID (native)** dołącza do JSON45 sekcję
`native_renderer_id.diagnostics`, także gdy tekstura ID jest niedostępna.
Host klasyfikuje pominięte rysowania po potwierdzonych zakresach instancji
oryginalnego wywołania. `background` oznacza rozpoznanego właściciela
spoza zestawu kandydatów NPC. Przy braku dowodu grupa to `unknown`.
Rysowanie z różnymi grupami wchodzi do każdej odpowiedniej sumy
`skipped_by_owner` i dokładnie raz do `skipped_by_owner_mask`.
Flagi 1, 2 i 4 odpowiadają NPC, tłu i nieznanemu właścicielowi.

`skipped_by_reason` podaje pierwszy warunek, który zatrzymał ścieżkę ID.
`variants` grupuje pominięcia według tego warunku, maski właścicieli,
potwierdzonego sesyjnego ID PSO i dostępnych hashy VS/PS. Przygotowanie
wariantu rozróżnia kolejkę, kompilację i odrzucenie. Liczba instancji
obejmuje drawy z potwierdzoną liczebnością, a `uncounted_instance_draws`
ujawnia wywołania pośrednie bez takiej liczby. Ogólny `reason_name`
nadal jest podsumowaniem całej próby. Do oceny NPC służą osobne
liczniki w `diagnostics`.

`limits` zapisuje próg, liczbę trafień i rodzaj zdarzenia osobno dla
liczby i bajtów opisów PSO, kolejki wariantów, kopii deskryptorów, liczby
instancji w drawie, bufora etykiet, zasobów GPU oraz budżetów szczegółów
diagnostycznych. Trafienia limitu opisów PSO liczą drawy korzystające
z odrzuconych wcześniej opisów. Trafienia limitu deskryptorów liczą
wiązania, przy których zabrakło miejsca. Liczniki dotyczą wybranej
klatki. Szczegóły mieszczą do 2048 grup wariantów, a `unlisted_draws`
ujawnia pozostałe pominięcia bez utraty sum według powodu i właściciela.

Odczyt diagnostyki sprawdza klatkę i fence oraz sumę wszystkich pominięć.
Kopie deskryptorów są ograniczone do bieżącej klatki zadania, także gdy
worker odczytuje poprzednią. Nowy kontrakt diagnostyki jest sufiksem
`rg_host` z wersją 1. Kwalifikacja shaderów i format tekstury ID
pozostają z 0.36.2.

Testy poza grą potwierdziły dokładne sumy dla mieszanych właścicieli,
osobne przyczyny i limity, zachowanie liczników po ucięciu szczegółów
oraz odrzucenie niewłaściwej klatki lub fence. Sprawdzono JSON dla
zapisanego i niedostępnego obrazu ID. Oba DLL zbudowano w Release
i Debug. ZIP do Vortexa ma 1 011 962 B i SHA-256
`de12296063ff7035669b4d76d76d72bfc7f13cf5216710cfc040f444a9f789ce`.
Gry nie uruchamiano.

## 0.36.4 / cvdc.45 — bufor etykiet instancji

W serii z 9 grudnia 2026 r. na grze 2.50 sześć przechwyceń zapisało
natywne RGB i diagnostykę. W pięciu klatkach wystąpił limit przesyłania
etykiet, który objął 536 drawów NPC i 197 drawów z rozpoznanym tłem.
Żadna z sześciu klatek nie zapisała eksperymentalnej tekstury ID.

Poprzednia alokacja obciążała budżet sumą `StartInstanceLocation` i liczby
instancji w każdym drawie. IA zaczyna czytanie etykiet od indeksu
`StartInstanceLocation`, więc miejsce przed nim służy wyłącznie do
wyznaczenia adresu początku widoku. Teraz etykiety są układane od końca
bufora 1 MiB. Widok slotu 15 zaczyna się o długość prefiksu przed
etykietami i kończy za ostatnią etykietą tego drawu. Prefiksy mogą się
pokrywać, a zapisane zakresy etykiet nie nakładają się. Wszystkie widoki
mieszczą się w części alokacji przed markerami. Oryginalny draw zachowuje
swoje argumenty i strumienie, w tym indeks startowy.

JSON46 rozszerza `native_renderer_id.diagnostics` o `instance_upload`.
`label_bytes` mierzy rzeczywisty zapis etykiet, `prefix_bytes_avoided`
sumuje pominiętą rezerwację w przyjętych drawach, a `max_prefix_bytes`
obejmuje też próby odrzucone na tym etapie. `oversized_views` liczy
widoki, które nie zmieściłyby się nawet w pustym buforze. Diagnostyka w
wersji 2 zachowuje obsługę dotychczasowego rozmiaru struktury w wersji 1.
Kwalifikacja shaderów, w tym pomijanie nieobsługiwanych operacji wave,
pozostaje zgodna z dotychczasowym kontraktem.

Test WARP odtworzył przepełnienie na poprzednim kodzie dla dwóch drawów
po dwie instancje z indeksem startowym 200 000. Po zmianie sprawdzono
ich etykiety i draw z indeksem zero, zachowanie oryginalnego wejścia
per-instancja i `SV_InstanceID`, granice widoków, miejsce markerów oraz
odczyt obu wersji diagnostyki. Do próby w grze wystarczy powtórzyć
zrzuty przy włączonym **Experimental renderer ID (native)** i
**Native RGB**. W manifestach sprawdź `tagged_draws`,
`limits.instance_upload.hits` i nowe pola `instance_upload`.

## 0.36.5 / cvdc.46 — WaveActiveBitOr w GBuffer

W serii 0.36.4 trzy rzeczywiste pary VS/PS odpowiadały za 166
pominiętych drawów NPC ze statusem `shader_unsupported`. Oba PS
wykorzystują `WaveActiveBitOr(i32)` do scalania bitowych masek
warstw materiału w grupie pikseli. Zapis ID dopuszcza klasę z jedną
taką instrukcją w PS SM 6.0. O zgodności decydują opcode i operand
OR, deklaracja, flaga wave modułu oraz dotychczasowe warunki PSO.
Hashe służą diagnostyce i doborowi próbek do testu. Shader wave z
`discard` i pozostałe operacje wave lub quad są nadal pomijane.
Dotychczasowe kontrole UAV, wczesnej głębi i układu wyjść pozostają
w mocy. Rozszerzenie dopisuje wejście etykiety i prywatne wyjście
`R32_UINT`, zachowując oryginalną instrukcję, sterowanie i zasoby.
Format maski, schemat JSON46 i interfejs hosta zachowują wersje.

Na NVIDIA GeForce RTX 4070 Ti ze sterownikiem 621.01 porównano
pięć oryginalnych par VS/PS z cache gry 2.50 z wariantami tworzonymi
przez kod wydania. Trzy pary z ostatniej sesji mają cztery cele
GBuffer. Dwie pary z wcześniejszych przechwyceń mają trzy cele.
Próby A/B/A użyły syntetycznej geometrii, skinningu, tekstur i masek
warstw. Pięć scenariuszy na parę obejmowało maskę zerową, pojedynczy
bit, przestrzennie zróżnicowane maski warstw oraz odwrócone trójkąty
z blokadami głębi i stencil. Przełączenie masek materiału zmieniało
wyjście kontrolne GBuffer. W 25 porównaniach A/B sprawdzono łącznie
15 068 160 bajtów. Wszystkie oryginalne cele GBuffer, piksele D32
i płaszczyzna S8 były identyczne bitowo. Osobno potwierdzono obie
dodatnie etykiety z tego samego drawu oraz brak etykiet w fragmentach
odrzuconych przez testy głębi i stencil. Testy kwalifikacji DXIL
potwierdziły obsługę dotychczasowych przypadków bez wave i odrzucenie
wariantów z inną operacją wave, drugą redukcją, quad, UAV,
wczesną głębią lub połączeniem wave i `discard`.
Odtworzenie pokrycia ubrań w rzeczywistych scenach pozostaje próbą w grze.

## 0.36.6 / cvdc.47 — nieblendowane włosy w natywnym ID

W sześciu zrzutach z 14 grudnia diagnostyka powiązała 124 przebiegi
włosów z 28 NPC. Klasyczna maska odtwarzała te przebiegi, a ścieżka
oryginalnego ID pomijała ich węzeł `Hair_Opaque`. W zrzucie blond NPC
z 10:51:34 na 721 pikselach zachowała się etykieta osoby z tyłu.

Host kwalifikuje teraz jednoznaczne węzły `CRenderNode_RenderElements`
z grupy `Hair_Opaque` w tym samym zatwierdzonym łańcuchu typu 1.
Węzeł i gotowy wariant potoku muszą należeć do tej samej klasy.
Kwalifikacja włosów wymaga czterech wyjść GBuffer, `SV_DepthLessEqual`,
`SV_Position` z interpolacją noperspective sample, `discard`,
jednej próbki i D32S8 z testem GREATER_EQUAL oraz stencil EQUAL bez
zapisu stencil. Wyjście głębi zachowuje własny indeks elementu DXIL,
a dodatkowy cel ID otrzymuje osobny indeks i wiersz. Oryginalny PSO
i jego deskryptory wracają po rysowaniu. Zachowujemy dotychczasowe
kontrole właściciela, zasobów, klatki i limitów. Blending, UAV, wymuszona
wczesna głębia oraz pełnoekranowe przebiegi włosów są poza kwalifikacją.
Hashe par służą doborowi próbek testowych. ABI, JSON46 i format ID
pozostają zgodne z 0.36.5.

Na RTX 4070 Ti uruchomiono pięć zaobserwowanych par VS/PS z cache gry
2.50 na syntetycznej geometrii i teksturach. W 30 porównaniach A/B/A
sprawdzono cztery cele GBuffer i obie płaszczyzny DSV. Wszystkie
20 736 000 bajtów porównanych wyjść były identyczne. Każda para zapisała
dwie etykiety instancji w pikselach przechodzących testy. Poprzednia
etykieta pozostała w obszarach odrzuconych przez materiał, głębię lub
stencil. Próba objęła oba ustawienia zapisu głębi, a warianty z
blendingiem lub stencil ALWAYS zostały odrzucone. Powtórzono również
25 porównań GBuffer z 0.36.5 i uzyskano zgodność bitową.

W grze włącz **Experimental renderer ID (native)** i **Native RGB**.
Zrób F8 przy blond NPC, najlepiej z innym NPC częściowo zasłoniętym
przez włosy. Jeżeli pierwszy zrzut zgłasza przygotowanie wariantów,
powtórz F8 w tej samej scenie. Porównaj `pre_dlss/npc_renderer_id.dds`
z natywnym RGB i zachowaj `capture.json`. Opcjonalnie dołącz klasyczną
maskę oraz **Mask and draw-owner details** do porównania. Rzeczywiste
pokrycie włosów w grze pozostaje do sprawdzenia.

## 0.36.7 / cvdc.48 — hair_proxy i ID po DLSS

W serii 0.36.6 pozostało 237 pikseli z etykietą maski klasycznej bez
dodatniej etykiety ID. Wszystkie dotyczyły postaci z odrzuconym
przebiegiem `hair_proxy` (PS `6404cbe7…`). Wariant ma cztery
cele GBuffer, `SV_DepthLessEqual`, `SV_Position` w trybie noperspective
sample i używa `SV_ClipDistance` z VS. Nie ma `discard`, a oryginalny
potok ma stencil ALWAYS. Klasa jest rozpoznawana po tych cechach
i potwierdzonym `Hair_Opaque`. Hashe służą doborowi próbki GPU.
Nadal wymagamy GREATER_EQUAL, D32S8, jednej próbki, braku blendingu,
efektów ubocznych UAV, zapisu stencil i wymuszonej wczesnej głębi.
Kwalifikacja `discard` i stencil EQUAL z 0.36.6 nadal opiera się
na osobnym warunku. Kombinacja `discard` i ALWAYS pozostaje poza
zakwalifikowanym zakresem.

Na RTX 4070 Ti wykonano sześć prób A/B/A rzeczywistej pary VS/PS z
cache 2.50 na syntetycznej geometrii. Obie konfiguracje zapisu głębi
porównano dla dwóch instancji, aktywnego clip distance oraz blokady
głębi z różnymi wartościami stencil. Cztery cele GBuffer, D32 i S8
były zgodne bitowo we wszystkich próbach, łącznie 4 147 200 bajtów.
Etykieta zmieniała się tylko w pikselach zaakceptowanych przez
oryginalny potok. Próby potwierdziły też odrzucenie zapisu stencil,
blendingu i niewłaściwego połączenia `discard` z ALWAYS. Test
regresji GBuffer z wave przeszedł 25 porównań.

Nowy przełącznik **Experimental renderer ID (Post-DLSS)** kopiuje
natywną i wyjściową głębię we właściwych etapach tej samej klatki
i weryfikuje wymiary wyjściowego RGB. Kolektor wykonuje odwzorowanie
podczas odczytu na workerze, wspólnie z klasyczną maską, jeśli obie są
potrzebne. Dodatnie etykiety zachowuje przy istniejącej tolerancji
porównania głębi. Niezgodne piksele i źródłowe `UINT32_MAX` pozostają
nieznane. JSON47 raportuje liczniki w `post_dlss_renderer_id`.
Brak źródłowego ID skutkuje jawnym statusem niedostępności obu domen.
Baza źródłowa REDGraph i ABI hosta pozostają zgodne z 0.36.6.
Test poza grą sprawdził tryb natywny, samodzielny zapis po DLSS,
wspólne odwzorowanie z maską klasyczną, odrzuconą głębię i brak
źródłowych etykiet. Wynik po DLSS jest przestrzennym odwzorowaniem
etykiet z kontrolą głębi. Walidacja z rzeczywistym RGB DLSS zostaje
do próby w grze.

## 0.36.8 / cvdc.49 — diagnostyka odrzuconych potoków ID

W serii 0.36.7 potok `hair_proxy` odrzucono 91 razy jako
`variant_pipeline_unsupported`. Sam kod przyczyny nie wskazywał
niespełnionego warunku. JSON48 zapisuje w
`native_renderer_id.diagnostics.variants[].pipeline_rejection` listę
niespełnionych warunków kwalifikacji. Dołącza oryginalne `read_mask` i
`write_mask` stencil oraz porównanie i operacje `fail_op`,
`depth_fail_op` i `pass_op` dla obu ścian. Zapis obejmuje wartości
D3D12 i ich nazwy, jakość próbkowania oraz liczbę elementów IA.
Pominięcia przed kwalifikacją PSO, takie jak kompilacja w toku, mają
`pipeline_rejection: null`.

Worker publikuje wynik kwalifikacji razem ze stanem przygotowania
wariantu. Diagnostyka wiąże go z potwierdzonym sesyjnym ID PSO i
obowiązującym powodem pominięcia. Dodatkowe dane wchodzą do istniejącego
budżetu diagnostyki. Nowa funkcja `renderer_id_diagnostics_v3` jest
dopisana na końcu `rg_host`. Poprzednia funkcja zachowuje rozmiary
wierszy i zwraca wersję 1 lub 2 dla dotychczasowych klientów.
Reguły kwalifikacji PSO i zapisu obrazów odpowiadają 0.36.7.

Próba WARP użyła pary `hair_proxy` z cache gry 2.50 i zadanych stanów
stencil. Przy włączonym zapisie operacje na obu ścianach wywołały
osobne przyczyny odrzucenia. Przy zerowej masce zapisu ta sama para
utworzyła wariant. Test sprawdził asynchroniczne przekazanie
diagnostyki, zliczanie pominięć, odrzucenie odczytu przed fence,
zgodność wersji 1 i 2 oraz dane JSON48 dla wersji 3.

Do próby wystarczy włączyć jeden przełącznik **Experimental renderer
ID** i zrobić F8 w scenie z włosami w tle. Gdy wariant czeka na
kompilację, powtórz zrzut w tej samej scenie. Dodatkowa diagnostyka
masek nie jest potrzebna do zapisania wyniku kwalifikacji.

## 0.36.9 / cvdc.50 — hair_proxy z zapisem stencil

W zrzutach z 16 grudnia wersja 0.36.8 odrzuciła 34 rysowania
`hair_proxy` z zaznaczoną operacją zapisu dla obu ścian. Zapisany
stan to stencil ALWAYS, maska odczytu `0xE0`, maska zapisu `0xFF`
i operacje KEEP, KEEP, REPLACE dla obu ścian.

Kolektor dopuszcza tę konfigurację dla `hair_proxy` z `SV_ClipDistance`
i bez `discard`, przy dotychczasowych warunkach DXIL, PSO i `Hair_Opaque`.
Kwalifikacja wynika z cech modułów i stanu potoku. Wariant dopina cel
etykiet do tego samego rysowania i używa oryginalnego DSV, stanu
stencil i dynamicznego `StencilRef`. Osobna kwalifikacja stencil EQUAL
zachowuje warunek braku zapisu. Diagnostyka v3, JSON48 i format ID
pozostają zgodne z 0.36.8.

Na RTX 4070 Ti wykonano 12 porównań A/B/A rzeczywistej pary
shaderów z cache gry 2.50 na syntetycznej geometrii. Próby objęły
obie strony trójkąta, dwa tryby zapisu głębi, sześć wartości
`StencilRef`, klipowanie i obszary zasłonięte przez głębię.
Cztery cele GBuffer, płaszczyzna D32 i płaszczyzna S8 dały
identyczne 8 294 400 bajtów. W zaakceptowanych fragmentach stencil
otrzymał bieżący `StencilRef`, a dodatkowy cel otrzymał właściwą
etykietę. W odrzuconych fragmentach kontrola potwierdziła zachowanie
poprzednich wartości. Test odrzucił między innymi inne maski,
asymetryczne operacje i zapis stencil przy niepowodzeniu testu.
Pokrycie rzeczywistej sceny wymaga zrzutu z gry.

## 0.36.10 / cvdc.51 — cache wariantów PSO

W serii 0.36.9 29 rysowań `hair_proxy` pominięto, ponieważ 1024 wpisy
zajęły opisy PSO utworzone wcześniej przez grę. Slot był przydzielany
przy tworzeniu oryginalnego potoku, jeszcze przed próbą zapisu ID.

Host zachowuje opis PSO i przydziela slot wariantu przy pierwszym
kwalifikującym się rysowaniu w przechwytywanej klatce. Opisy są
ograniczone do 48 MiB i współdzielą bytecode tylko przy zgodności
wszystkich bajtów. Przy pełnym cache 1024 wariantów host odzyskuje
miejsce po zakończonym odrzuceniu albo usuwa najdawniej żądany gotowy
wariant z klatki ukończonej przez GPU. Usunięty PSO jest zwalniany
przez `retire`. Kolejne żądanie może odtworzyć wariant z zachowanego
opisu. Zadania w kolejce lub kompilacji zachowują swoje sloty.

JSON48 nadal raportuje `pipeline_cache_limit`. Licznik
`pipeline_entries` dotyczy braku dostępnego slotu wariantu, a
`pipeline_bytes` dotyczy budżetu opisów PSO i bytecode. Przejściowy
brak slotu można ponowić w następnej klatce przechwycenia.

Próba WARP zachowała 1500 opisów i zakwalifikowała parę `hair_proxy`
z cache gry zgłoszoną po przekroczeniu dawnej granicy 1024 opisów.
Przy symulowanym pełnym cache sprawdzono usuwanie po zakończonym
fence, ochronę kompilowanych wariantów, ponowną kompilację i próbę
po przejściowym braku slotu. Test wykonano poza grą.

## 0.36.11 / cvdc.52 — hair_proxy z discard i zapisem stencil

Seria z 0.36.10 ujawniła `hair_proxy` z PS `94fa93f8`, którego pojedynczy
`discard` uruchamiał regułę EQUAL bez zapisu. Potok gry miał po obu
stronach ALWAYS oraz KEEP, KEEP, REPLACE, z maskami `0xE0` i `0xFF`.

Reguła ALWAYS/REPLACE dopuszcza teraz zero lub jedną instrukcję
`discard` pod warunkiem `SV_ClipDistance` w VS, konserwatywnego
`SV_DepthLessEqual` w PS, dokładnego stanu stencil oraz pozostałych
kontroli DXIL, PSO i węzła `Hair_Opaque`. Kwalifikacja opiera się na
kodzie i stanie potoku, bez listy hashy. Zachowujemy oryginalny
`discard`, DSV i dynamiczny `StencilRef`. Etykiety z natywnego ID
trafiają do odwzorowania po DLSS z istniejącą kontrolą głębi.

RTX 4070 Ti z warstwą debug D3D12 wykonał 12 prób A/B/A rzeczywistej
pary `ced4ca9d`/`94fa93f8` z cache 2.50 na syntetycznej geometrii.
Porównano oba tryby zapisu głębi, obie strony, sześć wartości
`StencilRef`, clip distance, zasłonięcie i trzy wzorce `discard`
sterowane źródłową teksturą PS. Cztery cele GBuffer, D32 i S8 były
bitowo identyczne we wszystkich 8 294 400 porównanych bajtach.
Test sprawdził oba ID instancji i zachowanie poprzedniego ID, głębi
i stencil w 40 592 fragmentach odrzuconych przez `discard`.
Sprawdzono dotychczasowe kwalifikacje EQUAL bez zapisu i ALWAYS/REPLACE
bez `discard`, a także odrzucenie innych masek, asymetrii i operacji
zapisu przy niepowodzeniu. Walidacja pokrycia włosów i odwzorowania
etykiet po DLSS wymaga zrzutu z gry.

## 0.36.12 / cvdc.53 — przygotowanie wariantów ID przed zrzutem

W zrzucie 0.36.11 z 17:42:06 dwa rysowania kart włosów NPC 867
trafiły do `variant_queued`. Ta sama para shadera pojawiała się później
w ID. Włączony zapis natywnego ID albo ID po DLSS zgłasza teraz potoki
już w zwykłej rozgrywce z rzeczywistych, indeksowanych rysowań
`CRenderNode_RenderElements` głównego widoku. Obserwacja sprawdza
tożsamość związanego PSO oraz stan bieżącej listy. Nie podmienia PSO
ani celów gry i nie stanowi dowodu dopuszczenia drawu do zapisu.

Warianty przygotowuje dotychczasowy worker. Stan stencil służy wyłącznie
priorytetowi włosów. Pełna kwalifikacja nadal sprawdza DXIL i PSO.
Przygotowanie w tle ograniczamy do 6 zgłoszeń włosów i 2 pozostałych na
klatkę. Przy co najmniej 16 oczekujących zadaniach nie dodajemy zadań w tle.
Dla zwykłego GBuffer próg wynosi 8. Bieżące przechwycenie przesuwa swój
oczekujący wariant przed zadania tła i ma nadal limit 256 zadań. Zadania
tła korzystają z istniejących budżetów cache i nie wypierają gotowych PSO.
Ostatnie 128 z 1024 slotów jest dostępne dla zgłoszeń włosów i przechwyceń.
Po wyłączeniu zapisu ID lub opuszczeniu rozgrywki host przestaje zgłaszać
potoki w tle. Dotychczas zgłoszone zadania mogą się zakończyć.

Opcjonalny sufiks `renderer_id_prewarm` API hosta ma wersję 1. Dotychczasowe
prefiksy, diagnostyka v3 i JSON48 pozostają zgodne. Nadal może pojawić się
`variant_queued` albo `variant_compiling`, gdy nowe PSO pojawi się dopiero
w klatce zrzutu lub przygotowanie w tle nie zdążyło się zakończyć.

Na RTX 4070 Ti sprawdzono, że worker przygotowuje rzeczywistą parę
`42fc0fe8`/`58585916` poza przechwyceniem i etap pierwszego zrzutu
korzysta z gotowego PSO. Próba kolejki sprawdziła limity, rezerwę dla
włosów, przesunięcie oczekującego wariantu na żądanie zrzutu oraz
ochronę używanego wariantu przed usunięciem przed fence. Gry nie uruchamiano.

## 0.36.13 / cvdc.54 — śledzenie deskryptorów ID w długiej sesji

W serii 0.36.12 209 z 608 prób miało widocznych NPC w replayu i nie
zapisało pary ID. Wszystkie 209 miały pominięcia `target_snapshot`.
Ślad pokazał między innymi poprawny DSV i cztery nieznane RTV. Stary
rejestr miał limit 32 768 adresów per typ i przechowywał wpisy po
wygaśnięciu sterty. Flaga `descriptor_tracking_limited` pozostawała
ustawiona również po błędzie identyfikacji zasobu albo wyjątku.

Host obserwuje `CreateDescriptorHeap` od uzyskania urządzenia w
`GpuApi::InitDevice`. Dla 2.5 kontroluje odczyt wskaźnika wywołania
i zgodność wskaźnika z eksportem `D3D12CreateDevice`. Dla proxy
Streamline używa udokumentowanego `QueryInterface` do interfejsu
bazowego. Podpięcie przy pierwszym zaobserwowanym PSO pozostaje
dostępne, a diagnostyka wskazuje przyczynę braku wczesnego podpięcia.
Jeśli urządzenia mają różne zweryfikowane tablice COM, każde
wywołanie zostaje przekazane przez własną tablicę. Prywatna kopia
RTV i DSV korzysta z metody urządzenia wykonującego przechwycenie.

Opis jest przypisany do tożsamości COM urządzenia, typu, zakresu
i generacji sterty.
Prywatny obserwator COM oznacza jej wygaśnięcie bez utrzymywania
referencji do sterty. Host odpina przechwytywanie przy zamknięciu,
a kod obserwatora pozostaje zmapowany do końca procesu. Zwolniony
zakres przestaje być znany już przy następnym sprawdzeniu i jest
sprzątany zbiorczo. Kopia z nieznanego źródła unieważnia stary opis.
Limit to 32 768 wpisów per typ oraz 4096 stert łącznie. Przy zapełnieniu
żywymi wpisami nowe, niezaobserwowane deskryptory mają jawny brak
opisu i licznik odmowy. Dotychczasowe zamrożenie kopii celów przy OM
pozostaje częścią dowodu.

JSON49 dodaje `native_renderer_id.diagnostics.bindings`. Można
odróżnić brak obserwacji listy, OM i aktualnej klatki, brak sterty
lub opisu konkretnego slotu RTV albo DSV, niezgodność formatu,
rozmiaru, podzasobu lub próbkowania oraz limit kopii wiązań. Przy
jednym drawie może wystąpić kilka przyczyn. Podsumowania zliczają
je według maski właścicieli niezależnie od limitu wierszy wariantów.
`descriptor_tracking` zawiera liczniki sesji zamrożone przy
uzbrojeniu i przy wywołaniu kopii końcowej. Liczba żywych wpisów
jest mierzona po czyszczeniu wygasłych stert, a maksimum dotyczy
wpisów przechowywanych między czyszczeniami. Nowy sufiks hosta
`renderer_id_binding_diagnostics` ma wersję 1. Stare wywołania
diagnostyki i format masek pozostają zgodne.

Sprawdzenie poza grą przeszło przez 49 152 różne adresy slotów
w kolejnych syntetycznych generacjach. Potwierdzono ponowne użycie
adresu, rzeczywiste zapełnienie budżetu żywymi wpisami i odzyskanie
miejsca. Na WARP sprawdzono podpięcie i odpięcie metod urządzenia,
RTV i DSV, oba wywołania kopiowania oraz obserwację wiązań na dwóch
listach. Kontrola drugiej tablicy COM sprawdziła przekazanie prywatnej
kopii do jej własnej metody. Próba serializacji potwierdziła liczniki
według właściciela również przy braku obu plików ID.

W długiej próbie odbiorczej w grze włącz oba wyniki ID, RGB i
szczegóły masek. Zrób F8 z widocznymi NPC na początku. Następnie
uruchom F10 i przejdź przez różne dzielnice oraz wnętrza. Po
dłuższej sesji i ponownym wczytaniu porównaj `live_entries`,
`heaps_retired`, `entry_limit` i wyniki obu masek. Jeżeli któraś
para ID nie powstanie, sprawdź `skipped_by_check` i
`device_dispatch_status` w jej manifeście.

## 0.36.14 — wymagane wybrane maski ID

Mod Settings zapisuje przełącznik `RejectMissingRendererId`. Kolektor
zamraża jego wartość razem z wyborem wyników przy przyjęciu żądania.
Jeśli po gotowym odczycie klatki końcowej brakuje wybranej maski ID,
kolektor kończy próbę przed odczytem statycznych rigów i zapisem plików.
Log zawiera numer klatki, brakujący wynik, powód statusu ID renderera
oraz dostępne liczniki pominięć i wiązań dla NPC. Techniczne błędy
odczytu zachowują własne statusy. REDGraph cvdc.54 i schemat JSON49
pozostają zgodne z 0.36.13.

## 0.36.15 / cvdc.55 — discard i WaveActiveBitOr w GBuffer

W serii 0.36.14 z 17 grudnia `bfbd4f5d` i `1762cfee` odpowiadały
za 1394 z 1451 pominiętych rysowań NPC z powodem `shader_unsupported`.
W zrzucie 11:22:34 ślad wiązał pierwszy PS z kombinezonem NPC 8195,
a w zrzucie 11:48:22 z kamizelką, koszulą, spodniami i obuwiem NPC 25822.

Host kwalifikuje czterocelowy GBuffer i PS SM 6.0 z pojedynczym
warunkowym `discard` przed `WaveActiveBitOr(i32)`. Instrukcja
`discard` musi znajdować się w bloku wejściowym, przed rozgałęzieniem.
Wariant zachowuje oryginalny przepływ sterowania, redukcję i zapis
koloru. PSO wymaga pełnej maski próbkowania, jednej próbki, pełnego
wypełnienia bez conservative raster i biasu, D32S8 z GREATER_EQUAL
i stencil ALWAYS na obu ścianach. Dozwolone są KEEP przy niepowodzeniu
oraz symetryczny KEEP albo REPLACE przy powodzeniu. Kwalifikacja
odrzuca niezweryfikowane układy, inne operacje wave i quad, UAV oraz
wymuszoną wczesną głębię. ID po DLSS korzysta z istniejącego
odwzorowania z kontrolą głębi. ABI i JSON49 są zgodne z 0.36.14.

Z kodem wydania na RTX 4070 Ti, sterownik 621.01, wykonano 27 prób
A/B/A trzech oryginalnych par z cache 2.50
`c2fbcbe4 / bfbd4f5d`, `561b0b66 / bfbd4f5d` i
`80dfaee1 / 1762cfee`. Trzy dodatkowe próby użyły pary bez
`discard` jako kontroli. Wszystkie cztery cele GBuffer, D32 i S8
były zgodne bitowo we wszystkich 20 736 000 porównanych bajtach.
Sprawdzono mieszane i całkowite odrzucanie teksturą, zmienną maskę
warstw, obie strony geometrii, KEEP i REPLACE oraz oba tryby zapisu
głębi. W 82 191 odrzuconych przez `discard` i 6729 zasłoniętych
fragmentach zachowała się poprzednia etykieta. Obie instancje
otrzymały własną etykietę w zaakceptowanych fragmentach.
Sześć dodatkowych prób regresji na rzeczywistej parze włosów
`ced4ca9d / 94fa93f8` potwierdziło zgodność kolejnych 4 147 200
bajtów dla stencil EQUAL bez zapisu i ALWAYS/REPLACE. Kontrole
ujemne DXIL odrzuciły inną operację wave, drugą redukcję, quad, UAV,
wczesną głębię i `discard` po redukcji. Pokrycie w scenach gry
pozostaje do sprawdzenia.

## 0.36.16 / cvdc.56 — pełna poza ciała i odrzucanie całego zrzutu

W zrzucie 0.36.14 z 11:18:22 NPC 1180 miał 71 wpisów w rigu ciała.
Rzeczywista siatka i runtime binding miały po 18 macierzy. Potwierdzony
draw zawierał wszystkie 18 nazwanych pozycji z palety, lecz `LeftHand`,
`RightHand`, `LeftFoot` i `RightFoot` były `null` już w 3D. Dotychczas
kolektor eksportował tylko wpisy powiązane z macierzami tej siatki.

Skinning API 11 dopisuje nazwany model-space input do `rg_skinning_sample`.
Host zachowuje prefiks dla starszych klientów. Obserwacja używa już
istniejących hooków `SourceDispatch` i `UpdateSkinning`. Sprawdza znane
wywołania żywej pozy `29b2daa` i `2131500` z pliku EXE 2.5. Wejście ma
spany nazw, rodziców i model-space pod `+0`, `+20h` i `+38h`. Ścieżka
`4e4b4c` i zasobowe bufory pozy referencyjnej są wyłączone z tej obserwacji.
Host porównuje przed i po oryginalnym wywołaniu pełne nagłówki i bajty,
weryfikuje powiązanie z każdą potwierdzoną kością mapowania, wyklucza
rozpoznane wstawienia pozy referencyjnej i zachowuje tylko żywe punkty
wejścia. Kopie i ich wersje wchodzą do istniejących budżetów CPU.
Rozbieżność dodatkowych punktów między wersjami o identycznej palecie
blokuje rozszerzenie źródłowe. Bezpośredni dowód istniejących macierzy GPU
pozostaje dostępny. Kolektor sprawdza aktualny, przypięty rig, nazwę i
rodzica każdej kości oraz korzysta z istniejącego dowodu world właściwego
drawu. Nakładka cyjanowa nadal rysuje tylko kości sprawdzone w palecie GPU.

JSON50 oznacza źródło per punkt i rozróżnia pełne ciało, techniczne kości
i dodatkowe rigi. Zapis 2D lub 3D wymaga 66 punktów anatomicznych
standardowego humanoidalnego rigu dla każdego NPC wykrytego po DLSS.
Brakujący lub nierozpoznany rig, brak pozy, konflikt albo nieweryfikowalna
wybrana projekcja kończą próbę przed utworzeniem katalogu tymczasowego.
Klatki z punktami poza obrazem lub za kamerą zachowują statusy geometryczne.
Seria F10 zlicza `rejected` i kontynuuje. Log rozróżnia m.in. NPC spoza
obserwacji wstępnej, brak dowodu palety/world, niejednoznaczność źródła
i brakujące kości. Pokrycie w grze, w tym postacie wchodzące do kadru
między klatkami, pozostaje do weryfikacji.

Poza grą sprawdzono sygnatury i cele obu wywołań w lokalnym PE 2.5 oraz
zgodność 71 nazw profilu z zapisanym rigiem. Próby na kontrolowanych danych
sprawdziły odczyt punktu spoza palety, zmianę wejścia, rozbieżne pozy,
pamięć referencyjną i zachowanie prefiksu API. Po stronie zapisu sprawdzono
brak pojedynczej kości u drugiego NPC, punkt poza kadrem i za kamerą,
nieprawidłową projekcję, zapis samego 3D, pustą scenę i samo RGB. Próby
odrzucone nie utworzyły plików ani katalogów tymczasowych.

## 0.36.17 — szersza obserwacja kandydatów skinningu

Odbiór 0.36.16 z 18 grudnia: z 18 prób zapisano 7, a 11 odrzucono
(61,1%). Wszystkie odrzucenia miały przyczynę `outside_preliminary_observation`.
Dotyczyły 25 wystąpień NPC z końcowej maski, z których 17 miało pełny
szkielet w innych zapisanych klatkach tej sesji. Odstęp wynosił 5–6 klatek
hosta. W 7 zapisanych klatkach wszystkie 235 wystąpień NPC miały po 66
punktów ciała, w sumie 15 510 punktów. Spośród nich 9808 pochodziło ze
dopasowanego wejścia skinningu, a 5702 bezpośrednio z palety GPU. Wszystkie
wymagane projekcje były dostępne, także 86 punktów poza kadrem.

Kolektor przygotowuje obserwację skinningu dla sumy zbiorów kandydatów z
uzbrojenia wstępnej próby i ponownego odczytu frustum na wątku gry przy
rejestracji. Oba zbiory korzystają z dotychczasowego filtra potencjalnej
widoczności, wraz z niepewnymi bounds. Do rejestracji trafiają również
NPC z zerową liczbą pikseli w masce wstępnej. Przypięte źródła animacji
kompletujemy przed otwarciem obserwacji hosta. Zbiór surowych rootów grafu
pozostaje ograniczony do wstępnie widocznych NPC, ponieważ oczekiwanie na
wszystkie zasłonięte rooty mogłoby blokować uzbrojenie klatki końcowej.

Zakres obserwacji i wynik rejestracji źródeł są zachowane przez rearm.
JSON51 zapisuje `sample_collection_npc_ids`, `preliminary_visible_npc_ids`,
`preliminary_frame`, `source_registration_result` oraz liczniki widoczności
końcowej, nowo widocznych NPC w zakresie i poza zakresem. Log `Skinning
visibility` podaje te liczniki także dla prób odrzuconych. Statyczne rigi,
punkty i próbki pozy eksportujemy dla NPC z dodatnim `postPixels`.
`outside_candidate_observation` oznacza nowo widocznego NPC bez rejestracji
w rozszerzonym oknie. Braki w obserwowanym zbiorze oraz brak wymaganej
projekcji nadal odrzucają zrzut przy wybranej adnotacji 2D lub 3D.

Budżety CPU i GPU pozostają po 64 MiB i zachowują odrzucenie przy
przepełnieniu. Wcześniejsza rejestracja źródeł nie zmienia dowodów
tej samej klatki, wyboru wersji palety ani atomowej publikacji. Host
cvdc.56 i jego ABI pozostają zgodne. Po wdrożeniu w grze sprawdzić
`newly_visible_watched_npcs`, `visible_outside_watch_npcs`, odrzucenia
pozy oraz ewentualne przekroczenia budżetów. Przy szybkim zwrocie kamery
NPC spoza zamrożonego zbioru nadal może wymagać pominięcia próby.

Poza grą sprawdzono łączenie zbiorów bez duplikatów, pustą maskę wstępną,
rearm z innym zbiorem finalnym, końcowy odczyt wyłącznie widocznych ID,
tryb samego surowego grafu, błąd rejestru, przepełnienie rejestracji źródeł
i czyszczenie stanu. Próba zapisu potwierdziła pełną pozę nowo widocznego
NPC z obserwowanego zbioru, pominięcie niepełnej pozy zasłoniętego NPC oraz
brak jakichkolwiek plików przy niepełnej pozie widocznej postaci, NPC spoza
zbioru lub niepowodzeniu rejestracji źródeł. JSON i pliki trzech przyjętych
prób sprawdzono, łącznie z pustą sceną i osobnym zapisem 3D.

## 0.36.18 / cvdc.57 — izolacja dowodów i rejestracji skinningu

Przegląd 0.36.17 ujawnił cztery przypadki wymagające poprawy przed próbą
w grze. Skinning API 12 dopisuje na końcu `rg_host` cztery metody.
`skinning_gpu_owned` i `skinning_resolve_owned` wymagają także generacji
właściciela i epoki obserwacji. Starsze metody zachowują sygnatury i
odmawiają zwrócenia wieloznacznego wyniku.

`skinning_watch_state` raportuje epokę, stan obserwacji, aktywne kopie
źródeł oraz błędy i przepełnienia tej epoki. Przed oryginalnym UpdateSkin
i po nim host osobno dopuszcza odczyt źródła pod kontrolą epoki. Oryginał
wykonuje się bez blokowania naszym mutexem. Po anulowaniu stare wywołanie
nie może zapisać próbki ani oznaczyć nowego okna jako przepełnionego.
Również błędy metadanych append/draw są przypisane do okna właścicieli.
Kolektor zachowuje uchwyty do ustania kopii, sprawdza ich wygaśnięcie na
Running update i dopiero wtedy rozpoczyna nowe przygotowanie pozy.

`skinning_sources_partial` zwraca status każdego źródła. Niepoprawny
komponent lub konflikt jego opisów wyklucza tylko to źródło. Identyczny
duplikat może współdzielić to samo przypięcie. Globalny błąd lub przekroczenie
budżetu pozostaje błędem przechwycenia. JSON52 i log zachowują identyfikatory
odrzuconych źródeł bez adresów pamięci. Zapis i wymóg kompletu 66 kości
dotyczą nadal tylko NPC widocznych po DLSS.

Limit listy szczegółowej diagnostyki drawów właścicieli obcina wyłącznie
diagnostykę, a callback nadal zbiera dowody skinningu. Weryfikacja w grze
obejmuje dłuższą serię, szybką zmianę widoku, anulowanie i ponowne
uruchomienie nagrywania oraz oba tryby diagnostyki właścicieli.

Próby regresyjne poza grą na rzeczywistych funkcjach hosta i kolektora
potwierdziły rozdzielenie dwóch generacji właścicieli dla jednego drawu i
wersji CPU, odmowę wieloznacznej odpowiedzi starszego API, odrzucenie
próbki ze starej epoki i brak przeniesienia jej błędu do nowego okna.
Zablokowany oryginał UpdateSkin po wznowieniu nie zużywa budżetu nowej
obserwacji. Uchwyt pozostaje przypięty podczas aktywnej kopii. Sprawdzono
też rejestrację źródeł poprawnych, błędnych i powtórzonych, przepełnioną
listę drawów oraz przyjęcie kompletnej pozy widocznego NPC przy błędzie
źródła zasłoniętej postaci. Brak choćby jednej wymaganej kości widocznego
NPC nadal odrzuca zrzut.

### Odbiór nagrania 18.12.2026, 17:16:57–17:19:24

Użytkownik wykonał 49 prób w Cyberpunku 2.5 na 0.36.18, cvdc.57,
JSON52. Zapisano 35 (71,4%), odrzucono 4 (8,2%), a 10 (20,4%)
zakończyło się błędem technicznym. W poprzednim nagraniu 0.36.16
zapisano 7 z 18 i odrzucono 11 z 18 (61,1%), bez błędów technicznych.
Łączny udział niezapisanych prób spadł z 61,1% do 28,6%. Są to dwie
różne sesje rozgrywki. Wyniki porównują rzeczywistą skuteczność zapisu.

Wersja 0.36.18 zapisała 74 wystąpienia NPC nowo widocznych względem
klatki wstępnej dzięki rozszerzonej obserwacji. Wszystkie cztery
odrzucenia pozy dotyczą 7 wystąpień NPC spoza zbioru kandydatów
(`outside_candidate_observation`), o 17:17:00, 17:17:15, 17:18:42
i 17:19:18. Wszystkie 49 rejestracji źródeł i obserwacji zwróciło 0,
bez odrzuconych źródeł. Pozostałe 10 błędów ma wspólny komunikat
`skinning snapshot memory budget exceeded; no capture published`
w fazie `final_capture`. Log nie określa dokładnego miejsca ani
budżetu, który się przepełnił. Należy rozdzielić diagnostykę budżetu
CPU hosta, GPU hosta i kopii kolektora. Dla 14 niezapisanych prób
nie powstały katalogi przechwycenia.

W 35 zapisanych klatkach sprawdzono manifesty i wszystkie pliki DDS.
Wśród 708 wystąpień widocznych NPC każdy ma komplet 66 kości ciała,
łącznie 46 728 punktów 3D i projekcji 2D (46 398 w kadrze, 330 poza
nim). 21 392 punktów pochodzi z palety GPU, 25 336 z dopasowanego
wejścia skinningu. Wszystkie 3369 eksportowanych próbek mają potwierdzenie
palety i world drawu oraz właściwą epokę, klatkę i generację właściciela.
W rejestrze drawów każda próbka odpowiada temu samemu NPC, meshowi
i generacji właściciela zarówno przy pierwszym draw, jak i draw dowodu
GPU. W zapisanych klatkach nie wystąpiło powtórzenie starego klucza
`draw_id`/`append_sequence` dla różnych generacji właściciela.
Nie wystąpiło obcięcie listy drawów właścicieli ani flaga niepełnej
obserwacji. Dwanaście niedostępnych kości w komponentach uzupełniających
pozostaje jawne, poza obowiązkowym profilem 66 kości. Przegląd nakładek
potwierdza zgodne położenie pozy na sprawdzonych postaciach, także
pełną pozę kierowców częściowo widocznych przez szybę.

Wszystkie cztery maski (replay i ID, native i po DLSS) są obecne.
Liczebności etykiet zgadzają się z DDS i JSON. Odwzorowanie native→post
jest zgodne z regułą point-load dla wszystkich pikseli, przy zerowej
liczbie odrzuceń przez kontrolę głębi. Nie było błędu sparse mask ani
truncation diagnostyki ID. Maska ID zachowała 914 957 z 914 965 dodatnich
pikseli replay po DLSS z tą samą etykietą, bez konfliktów etykiet.
Dodatkowych pikseli ID było 43 876 po DLSS (14 754 native).

W części przypadków dodatkowe piksele ID prawidłowo uzupełniają
ubrania. Dla NPC 966 o 17:17:09 replay ma 7526 pikseli, a ID 10 612.
Katalog gry wiąże pominięty przebieg `a899cba0e323af49591798ae319e21bd`
/ `d11daf58b2bf656c917253e1de59abfb` z `multilayered`,
`renderstage_gbuffer_velbuff_regular`, `GarmentMeshSkinned`. Replay
odrzucał ten przebieg ze względu na etap geometrii lub topologię na
meshu spodni, koszuli i marynarki. Na obrazie starej maski są ubytki
ubrania, które metoda ID pokrywa. Podobnie NPC 1053 o 17:17:03 i NPC
1084 o 17:17:06. U NPC 1710 o 17:17:51 obu maskom brakuje małego
obszaru w okolicy ciemnych okularów/implantu optycznego. Brak dowodu,
który konkretny przebieg odpowiada za ten obszar. W ID wśród drawów
z rozpoznanym właścicielem NPC zarejestrowano 699 pominięć z powodu
`rtv_count_mismatch`, zero z powodu `shader_unsupported` i zero
osiągniętych limitów wariantów. Shadery z nierozpoznanym właścicielem
pozostają ograniczeniem tej oceny.

Nadal występuje przenikanie etykiet ID na nieprzezroczystą karoserię
pojazdów, np. 17:18:30 (NPC 2594/2597), 17:18:33 (3563/3564)
i 17:18:48 (3696). Usterka istnieje już w natywnej masce ID. Siedem
wystąpień etykiet należących do NPC nieobecnych w replay obejmuje
wyłącznie obszary pojazdów w tym nagraniu. Są to błędne etykiety
widoczności na karoserii. Podejrzenie dotyczy braku unieważnienia tagu
oryginalnego GBuffer przez geometrię zasłaniającą. Ustalenie przebiegu
odpowiedzialnego za konkretny piksel wymaga dalszego audytu. Zapis pozy
nadal wyznacza replay. Pokrycie ID pozostaje częściowe.

### 0.36.19 / cvdc.58 — kontrola zasłonięcia etykiet ID

Piksele pasażerów pozostawały na karoserii już w natywnej masce ID.
Dotychczasowy dodatkowy MRT mógł zachować etykietę nawet wtedy, gdy
późniejszy draw bez wariantu ID nadpisał głębię sceny. Dotychczasowa
kontrola native→post porównywała głębię sceny z głębią sceny po
odwzorowaniu. Sama ta zgodność pozostawiała stary tag.

`native_id_shader` rozszerza prywatny MRT do `R32G32_UINT`. Czerwony
kanał zapisuje etykietę instancji, zielony bity `SV_Position.z` jako
uint. W DXIL aktualizuje sygnaturę użycia pozycji oraz zależności PSV
nowych wyjść. Dla klasy z `SV_DepthLessEqual` sprawdza dodatkowo, czy
oryginalny PS zapisuje bezpośrednio Z pozycji. Kwalifikacja wynika z
DXIL i potoku. Oryginał zachowuje swoje wyjścia, discard, stencil i DSV.
Kopia obu kanałów ma wspólny marker, frame i fence. Stary odczyt
`renderer_id_mask` API1 nadal zwraca same etykiety, zaś dopisany
`renderer_id_fragments` API2 zwraca pary 32-bitowych wartości.

Kolektor po odczycie porównuje głębię każdego dodatniego tagu z pełną
natywną głębią geometrii tej samej klatki. Przy różnicy większej niż
`max(4 ULP(scene_depth), 1e-8)` albo niepoprawnej głębi nadaje etykietę
niepewną `UINT32_MAX`. 0 nadal oznacza wyczyszczony piksel lub znanego
właściciela spoza kandydatów. Zamieniona etykieta może dotyczyć geometrii
zasłaniającej o nieznanym właścicielu. Wynik w JSON53 jest w
`native_renderer_id.native_depth_validation` (`candidate_pixels`,
`matched_pixels`, `rejected_pixels`, `nearer_scene_pixels`,
`farther_scene_pixels`, `invalid_depth_pixels`). Natywny depth staje się
zależnością każdej opcji ID, a zapis dyskowy wynika z wyboru użytkownika.
Po DLSS kolektor odwzorowuje już sprawdzoną maskę natywną i wykonuje
dotychczasową kontrolę głębi. Pliki ID zachowują jeden kanał R32_UINT.
Przezroczyste powierzchnie i zbieżne głębie mogą pozostawać niejednoznaczne.
Replay nadal stanowi podstawę zbioru NPC do eksportu szkieletów.

Po dziesięciu przepełnieniach w 49 próbach 0.36.18 zwiększono trzy
oddzielne budżety z 64 do 256 MiB (CPU hosta, dowody GPU hosta i kopie
kolektora). Skinning API13 dopisuje limit, zużycie i flagi powodu do
`rg_skinning_watch_state` z zachowaniem starszego prefiksu. Powody
przepełnienia hosta są przypisane do epoki. Przy odrzuceniu loguje się
także pierwszą lokalną przyczynę kolektora. Dodatkowy MRT z odczytem
ma budżet 192 MiB (wcześniej 96 MiB); przejściowa kopia par po stronie
kolektora wlicza się do istniejącego budżetu obrazów 512 MiB.

Weryfikacja poza grą na RTX 4070 Ti objęła pięć rzeczywistych par
VS/PS klas GBuffer i dwie pary włosów (`6404cbe7`, `94fa93f8`),
po pięć scenariuszy A/B/A z zachowaniem bitowej zgodności GBuffer,
D32 i S8. We wszystkich siedmiu parach dodatkowy zasłaniający draw
bez MRT ID zachował 7571 dodatnich pikseli i pozostawił 1176 nieaktualnych
tagów, które kontrola głębi odrzuciła. Dalsze dwie pary włosów
`42fc0fe8`/`58585916` oraz `42fc0fe8`/`476a23ff` przeszły tworzenie
wariantu PSO i po pięć porównań z identycznym GBuffer, D32 i S8.
W tych dwóch przypadkach oryginalny shader odrzucił wszystkie fragmenty
przy sztucznych danych testowych, więc test nie potwierdził dodatniego
pokrycia tych wariantów. Na materiale ostatniego nagrania 66 par GBuffer
przeszło składanie i walidację DXIL z nowym MRT, a 3 pary bez wyjść
koloru pozostają poza klasą ID.

Test rzeczywistego odczytu D3D12 (WARP) sprawdził oba formaty API,
wiersze z paddingiem oraz markery, fence, rozmiar i frame. Test funkcji
kolektora sprawdził dopasowaną oraz odrzuconą etykietę, bliższą i dalszą
scenę, niepoprawną głębię i przeniesienie niepewności po DLSS. Test
hosta sprawdził oddzielne budżety 256 MiB, zgłoszenie przekroczenia,
zgodność starszego prefiksu i izolację epok.

Próba 0.36.19 w grze obejmuje zrzuty z kierowcami i pasażerami za
karoserią, częściowo widocznymi przez szyby oraz NPC przed pojazdami.
Włączyć RGB i obie maski replay oraz ID, a przy dłuższym nagraniu także
szkielety i diagnostykę odrzuceń. Sprawdzić pokrycie widocznych sylwetek,
liczniki niezgodności głębi i nowe przyczyny przepełnień w logu.
Weryfikacja na danych rzeczywistych pozostaje do wykonania przez użytkownika.

### 0.36.20 / cvdc.59 — tożsamość głębi i rozliczanie pamięci skinningu

Przegląd wersji 0.36.19 wykazał pięć obszarów do poprawy. W wykonanej
zmianie `renderer_id_scene_depth` rejestruje rzeczywisty zasób geometrii
przy kopii przed SetStreamlineConstants, a `renderer_id_depth_proof`
porównuje jego identyfikator z identyfikatorami DSV wszystkich udanych
instrumentowanych drawów. Obejmuje również drawy tła i nieznanych
właścicieli, które mogą nadpisać etykietę. Identyfikatory są lokalne dla
sesji i pochodzą z metadanych COM rzeczywistych zasobów. DSV mip0 i
slice0 odpowiadają subresource0 kopii głębi. Zasób źródła jest przypięty
do czasu bezpiecznego zwolnienia. Hooki DSV/RTV oraz ich kopii i
zamrażanie prywatnych deskryptorów korzystają ze wspólnej blokady, dzięki
której metadane odpowiadają skopiowanym deskryptorom.

Sprawdzamy jednoznaczną pozycję pre i post w tym samym zatwierdzonym
łańcuchu typu1. Wszystkie węzły ID muszą leżeć w grupach wcześniejszych
niż pre. Powtórna walidacja wymaga tej samej sygnatury i tych samych
obiektów grafu. Pre i post w jednej grupie są wiązane dodatkowo przez
dotychczasową kontrolę listy, wątku, klatki oraz kolejności kopii.
JSON54 zawiera `native_renderer_id.depth_resource_proof`, rozróżnia
brak obserwacji, błąd kontekstu lub układu źródła, konflikt zasobów,
niezgodność DSV i niepotwierdzony odczyt. Przy braku dowodu kolektor
uznaje obie maski ID za niedostępne. Reguła odrzucania brakujących
masek nadal wynika z wyboru użytkownika. API ID3 dopisuje dwie funkcje
do tabeli. Dotychczasowe odczyty API1 i API2 pozostają dostępne.

Rezerwację dowodu palety GPU przeniesiono do `copy_palette`, za kontrolę
potoku, grafu, zakresu IA, deskryptorów i stanu zasobu. Rozmiary obu
committed buffers podaje `GetResourceAllocationInfo`, z minimalnym
wyrównaniem 64 KiB na bufor. Każda rezerwacja ma miejsce w ograniczonej
tablicy `gpu_assets`. Zwalnianie nie tworzy nowych wpisów dynamicznych.
Nieudana alokacja oddaje rezerwację po zwolnieniu prywatnych zasobów,
a nagrana kopia przekazuje ją do wycofania po fence. Oba bufory i pin
silnikowej instancji zwalniamy z zachowaniem dotychczasowego marginesu
dwóch klatek. Rozliczenie kończy się po Release wszystkich referencji.
Nie zwiększano uzgodnionego budżetu 256 MiB.

Zamknięcie okna właścicieli oraz zmiana epoki są synchronizowane z
rezerwacją CPU i rejestrowaniem błędów. Callback rozpoczęty wcześniej
może zwolnić swoją rezerwację po zamknięciu, ale nie może dołączyć nowej
ani oznaczyć zamkniętej lub nowszej epoki błędem. Odczyt GPU rozwiązuje
wcześniej zamrożone dowody. Kolektor sprawdza stan także po rozwiązaniu
próbek. Rozliczanie lokalne obejmuje pojemność wektora próbek, kości,
wejściowej pozy i prób drawu oraz chwilowe kopie przy zmianie wersji.

Skinning API14 dopisuje pamięć oczekującą na Release i liczniki błędów
tworzenia GPU/readback, mapowania, informacji o alokacji oraz przygotowania
potoku. Zapisuje pierwszy draw i klatkę błędu wraz z reason i HRESULT.
Komunikat `Skinning GPU failure` trafia do logu przy końcowym odczycie
również wtedy, gdy późniejsza próba zapewniła kompletną pozę. JSON54
`skinning_observation.budget_at_readback` zachowuje te dane przy wybranej
diagnostyce skinningu. Prefiksy API12 i API13 zachowują dawny rozmiar,
a API13 zachowuje licznik aktywnych dowodów GPU.

Próby regresyjne poza grą potwierdziły następujące przypadki:

- 40 z 46 zachowanych grafów ma wymagane pre i post oraz prawidłową
  kolejność instrumentowanych grup. Pozostałe sześć nie ma wstawionego
  post node. W 35 manifestach 0.36.18 wszystkie 75 874 obserwowane drawy
  z natywnymi formatami 3/4 celów GBuffer miały jeden DSV wewnątrz klatki.
- Test funkcji grafu odrzucił zmianę sygnatury lub zbioru drawów, brak
  i duplikat punktu obserwacji oraz niewłaściwy rank submission.
- W WARP sprawdzono dwa rzeczywiste DSV, zgodność i konflikt źródeł,
  odwróconą kolejność obserwacji CPU, nieobecny punkt pre, markery/fence
  kopii ID oraz stary odczyt etykiet. Test rzeczywistych hooków COM
  potwierdził blokowanie równoległego nadpisania podczas kopiowania
  deskryptora i prawidłowy zapis głębi po ponownym użyciu uchwytu gry.
- Funkcja kwalifikacji palety przy zajętych 256 MiB odrzuciła niepasujące
  drawy ich własnymi przyczynami, bez zgłoszenia przepełnienia. Dopiero
  zakwalifikowany draw otrzymał przyczynę limitu GPU. Test rezerwacji i
  zwalniania sprawdził pełną pulę, utrzymanie obciążenia przed fence i do
  końca Release oraz odzyskanie miejsca po zakończeniu.
- Test epoki sprawdził callback wstrzymany przed rezerwacją, zamknięcie,
  odmowę rezerwacji i brak późniejszego błędu. Potwierdzono aktywny błąd
  budżetu, izolację nowej epoki, liczniki awarii GPU i stare prefiksy API.
- Funkcje kolektora sprawdziły zachowanie prawidłowej maski i odmowę
  zapisu native/post ID przy braku zgodności zasobu lub niespójnej
  metadanej. Dawna kontrola wartości głębi i niepewnej etykiety zachowana.

Ponowny przegląd ścieżek objął kolejność blokad deskryptorów, tożsamość
grafu przy ponownej walidacji, rezerwacje i ich zwalnianie, wyścig
zamknięcia obserwacji, błędy API oraz zgodność rozmiarów prefiksów.
Próba gry pozostaje do wykonania przez użytkownika. Sprawdzić 0.36.20
na dłuższym nagraniu z pojazdami i pełnymi opcjami pozy. Weryfikować
`depth_resource_proof`, `native_depth_validation`, wartości
`gpu_retiring_bytes` oraz przyczyny odrzucenia. Ograniczenia pokrycia
pikseli o zbieżnych głębiach i przezroczystości oraz widoczności pozy
wyłącznie z replayu pozostają osobnymi zagadnieniami.

### Odbiór 0.36.20 — nagranie 2026-12-19

W 146 próbach zapisano 107 zrzutów, 39 odrzucono, a 0 zakończyło się
błędem technicznym. W poprzednim nagraniu 0.36.18 zapisano 35 z 49 prób,
4 odrzucono przez kontrolę adnotacji i 10 zakończyło się przepełnieniem
budżetu skinningu. W 0.36.20 wszystkie zapisane klatki miały zgodne
identyfikatory DSV oraz kompletne wymagane szkielety. Maksima budżetu
skinningu wynosiły 153,70 MiB CPU i 78,12 MiB GPU z limitu 256 MiB.
27 prób odrzucono z powodu niepotwierdzonego Evaluate dla projekcji 2D,
8 z powodu braku maski ID, pozostałe 4 z powodu dostępności szkieletów.
97 pominiętych terminów interwału stanowi oddzielny licznik.

Ujęcie 01:05:41 z pojazdem miało 9508 pikseli natywnych i 28391 po DLSS
identycznych między replayem oraz ID, bez przenikania na karoserię.
Kontrola głębi usunęła 18 niezgodnych tagów. Materiał z samochodami był
ograniczony. W 95 z 107 klatek wystąpiły odrzucenia pikseli przez nową
kontrolę głębi natywnej. Łącznie odrzucono 385958 dodatnich tagów,
193637 z bliższą i 192321 z dalszą głębią sceny. W klatce 00:54:50
wyraźne ubytki widocznych ubrań tworzyły regularną siatkę. 95,2% pionowych
i 93,1% poziomych granic ubytków wewnątrz sylwetki było wyrównanych do
wielokrotności 16 pikseli natywnych. W tej klatce maska ID utraciła 77,4%
pokrycia replayu. Wszystkie dodatnie etykiety, które dotarły do etapu
native→post, przeszły kontrolę głębi po DLSS. W tym nagraniu nie zapisano
surowej głębi fragmentu ani obrazu native depth, dlatego nie można
ponownie obliczyć dokładnej różnicy dla pojedynczego odrzuconego piksela.

Porównanie masek 0.36.20 (`reports/maski-2026-12-19/porownanie-0.36.20.jpg`)

### 0.36.21 / cvdc.60 — głębia przy VRS i logiczna tożsamość tokenów DLSS

Na lokalnej RTX 4070 Ti potwierdzono VRS tier2 z rozmiarem płytki 16×16.
Próba GPU wykazała, że PS wykonany w trybie 2×2 może zapisać ten sam
`SV_Position.z` dla czterech pikseli, mimo że ich rzeczywista głębia DSV
jest różna. Wynik odpowiada również symetrycznym błędom bliżej/dalej i
siatce 16×16 z nagrania. Szczegółowego stanu VRS gry w tamtych klatkach
nie zapisano. [Dokumentacja VRS Direct3D 12](https://learn.microsoft.com/en-us/windows/win32/direct3d12/vrs)

Nie zmieniamy wariantu oryginalnego PS ani trybu cieniowania gry.
Kolektor zachowuje dodatni tag ID przy zgodnej głębi fragmentu i sceny
według dotychczasowej tolerancji. Przy rozbieżności ważnych wartości
dopuszcza go tylko wtedy, gdy natywny replay po zatwierdzonym GPU resolve
przypisuje ten sam piksel dokładnie tej samej osobie. Jest to niezależna
kontrola rzeczywistej głębi geometrii oraz właściciela. Nie przenosimy
dodatnich etykiet z replayu do brakujących pikseli ID. Niepoprawna głębia,
brak potwierdzenia, inna etykieta lub niejednoznaczność w replayu nadal
oznaczają nieznanego właściciela dodatniego tagu. Nie zmieniano tolerancji
ani warunków odrzucania przepełnionej puli sparse. Włączona dowolna opcja
ID powoduje wykonanie natywnego replayu, nawet bez wybrania jego pliku.
Nie uruchamia to zbierania pozy ani post replay, jeżeli nie są potrzebne.
JSON55 odróżnia zgodność bezpośrednią, zgodność potwierdzoną przez replay
i pozostałe odrzucone piksele; efekt przechodzi istniejącą kontrolę po DLSS.

W 2.5 SetConstants i EvaluateFeature niezależnie pobierają FrameToken
przez publiczną funkcję `slGetNewFrameToken` z jawnym numerem klatki.
Callsite 7eec97 (return 7eec9d) otrzymuje indeks z argumentu funkcji
Set, przekazanego z pola renderowanego kontekstu +1a0. Callsite 228f6a5
(return 228f6ab) pobiera ten sam typ indeksu z +1a0 kontekstu Evaluate.
W zainstalowanym sl.interposer.dll (SHA-256 w UPSTREAM.json) eksport
BA10 przekazuje argumenty do BA30. Implementacja porównuje jawny indeks
z ostatnim obiektem puli i obraca sześć slotów, jeśli indeks się różni.
Zatem ponowne żądanie tego samego indeksu po innym wywołaniu może zwrócić
inny adres, mimo tożsamości klatki. Sam adres może także zostać ponownie
użyty dla innego indeksu. Dawne logi miały jeden wspólny powód odrzucenia
Evaluate; nie dowodzą, że każde z 27 odrzuceń wynikało z rotacji tokenu.
[Publiczny kontrakt śledzenia klatek Streamline](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuide.md#210-frame-tracking)

Camera API11 obserwuje również publiczny eksport fabryki, z symetrycznym
odpięciem. Kopiuje wyłącznie jawny numer i zwrócony klucz tożsamości,
bez odczytu prywatnego układu FrameToken i bez wywoływania jego metod.
Receipts są związane z rzeczywistym callsite, klatką, widokiem, oknem
obserwacji i zwróconym obiektem. Zarejestrowane obiekty mają ograniczony
rejestr generacji. Nakładające się fabryki z różnymi obiektami mogą być
niezależne; konflikt indeksów tego samego slotu, utrata jego tożsamości,
nieczytelne dane, przepełnienie albo nieukończona fabryka podczas końcowej
kontroli unieważniają dowód. Dopiero dwa niezależnie potwierdzone numery
muszą się zgadzać. Nadal wymagamy jednego skutecznego Evaluate, zgodnego
viewportu, listy, tożsamości/extentów zasobów i wszystkich kontroli GPU,
macierzy, pozycji, osi i jittera. Prefiks `rg_camera_streamline` API10
zachowuje dotychczasowe 336 bajtów; kopia uwzględnia pojemność klienta.

Set i Tag rozpoczynają i kończą własną obserwację bez mutexa podczas
oryginału. Równoległe modyfikacje tych samych pól lub zmiana obserwacji
podczas Evaluate blokują certyfikat. Globalne liczniki obejmują również
wywołania rozpoczęte przed uzbrojeniem lub anulowaniem; stare ukończenia
nie nadpisują danych nowszej epoki. Nieobserwowany Tag może unieważnić
zapis poprzednich globalnych tagów wybranego viewportu, a nieobserwowany
Set powiązanie indeksu; wyjątek wymaga stabilnego, niezależnie ustalonego
innego viewportu lub indeksu. Kolejny Set po Evaluate unieważnia dowód
już przy rozpoczęciu wywołania i zachowuje wcześniejszy wynik diagnostyczny.
JSON55 i log odrzuceń 2D rozdzielają brak fabryki, powtórne użycie slotu,
niezgodność numeru, viewportu lub listy, wynik oryginału, liczbę Evaluate
i zmiany stałych/tagów. Wskaźniki pozostają wyłącznie wewnętrzne.

Weryfikacja poza grą na RTX 4070 Ti porównała syntetyczny cel koloru
i D32 bitowo w próbach A/B z oryginalnym PS i dodatkowym celem ID.
Późniejszy draw bez etykiety zasłaniał 3640 pikseli. Produkcyjne funkcje
kolektora zachowały wszystkie 24008 widocznych pikseli w trybach 1×1,
2×2 i z obrazem VRS o szachownicy płytek 16×16, odrzucając wszystkie
3640 pikseli zasłoniętych. Bezpośrednia kontrola odrzucała wszystkie
widoczne piksele w 2×2 i 12008 w szachownicy; potwierdził je replay.
Sprawdzono także inną/pustą etykietę replay, niepoprawną głębię,
odrzucanie niezgodnej głębi po DLSS oraz plan pracy dla opcji ID i RGB.

Próba kodu obserwatora z modelowaną rotacyjną fabryką i wywołaniami
Set/Tag/Evaluate objęła różne adresy tego samego indeksu, inny indeks,
recykling slotu przed i podczas wywołania, brak potwierdzenia fabryki,
duplikaty, zmianę danych, błędny wynik, viewport i listę, nakładające się
modyfikacje, późne ukończenie po ponownym uzbrojeniu i wcześniejszy prefiks
API. Nie uruchamiano Streamline w grze. Następny odbiór powinien sprawdzić
`replay_confirmed_pixels` w scenach z widocznymi ubraniami oraz pojazdami,
a w logu dokładne powody ewentualnych odrzuceń projekcji i zapis obu masek.

### 0.36.22 / cvdc.61 — rejestr RTV/DSV i statyczne wyposażenie NPC

Ostatnie nagranie 0.36.21 (20 grudnia, 14:39:47–14:49:03) obejmowało
104 próby, 60 zapisów i 44 odrzucenia. 34 odrzucenia dotyczyły braku
wyników ID, w tym 30 `no_tagged_draw`. W długiej sesji rejestr RTV zatrzymał
się na 32768 wpisach przy pięciu nadal żywych stertach. Licznik `entry_limit`
wzrósł do 98290. DSV miały około 1025 wpisów. Diagnostyka wiązań pokazała
brak opisu RTV w przebiegach NPC, mimo że właściciele byli obserwowani.
Nie wystąpiły odrzucenia techniczne ani odrzucenia projekcji 2D.

Rejestr opiera się teraz na rzeczywistym zakresie slotów każdej sterty
RTV/DSV, indeksując wpis bez alokacji podczas kolejnych kopii. Pojemność
wynosi 1 048 576 slotów na typ i 4096 stert łącznie. Górna granica tablic
opisu i rewizji to 72 MiB na typ. DSV mają dodatkową tablicę jawnych
opisów do 40 MiB. Dochodzą niewielkie znaczniki życia i mapa zakresów.
Zasoby oraz sterty otrzymują własny obserwator COM przez private data,
utrzymujący wyłącznie współdzieloną flagę życia. Kopiowane deskryptory
zachowują znacznik zasobu. Odczyt i kopia nie wykorzystują wygasłych
wpisów, a snapshot statystyk sprząta opisy zwolnionych zasobów. Zwolniona
sterta oddaje całą zarezerwowaną pojemność. Ponowne użycie uchwytu otrzymuje
nową rewizję. Brak obserwacji, błąd private data i przekroczenie limitu
pozostają jawne. JSON56 i binding diagnostic API2 zachowują rozmiar
dotychczasowej struktury, dodając liczbę `allocated_slots` w dawnym polu
rezerwowym. `entry_limit` liczy teraz odmowy przyjęcia sterty z powodu
limitu slotów. `live_entries` w snapshotach uwzględnia zwolnienia zasobów.

Dotychczasowy oddzielny rejestr DSV dla stencil i audytu ModifyDepth został
zastąpiony tym samym rejestrem opisu, urządzenia, sterty i życia zasobu.
Wiązania OM, Clear i BeginRenderPass obserwujemy razem z oryginalną
operacją pod blokadą zapisu deskryptorów. DSV zachowuje opis zamrożony
przy wiązaniu, nawet gdy CPU później nadpisze slot. Jawny opis i żywy
zasób są wymagane dla stencil/ModifyDepth. Przed prywatnym replay
bez zamrożonych w aktualnej klatce uchwytów ID porównujemy rewizje
wszystkich oryginalnych deskryptorów i trzymamy blokadę aż do restore.
Brak tej informacji blokuje replay, ponieważ przywrócenie zmienionego
uchwytu CPU mogłoby zmienić rzeczywiste cele gry. Zachowujemy istniejące
warunki stanów zasobów, grafu i GPU.

W kilku klatkach NPC 7715 miał kompletną sylwetkę z wyjątkiem słuchawek.
Zidentyfikowane materiały i siatki wyglądu `mechanic_05` odpowiadają
`citizen__aldecaldos_ma.app`. Zawarty w nim zwykły `entMeshComponent`
`h1_019_ma_hat__headphones0680` używa siatki `fde3cf9861d1604e`, której
nie było w mapie właścicieli. Dotychczasowy warunek `st.skinned` w
konstruktorze mesh proxy pomijał wszystkie takie komponenty.

Statyczny właściciel korzysta z istniejących hooków SetupRenderProxy,
konstruktora i destruktora proxy. W lokalnym PE 2.5 ustalono jeden
bezpośredni callsite statycznego SetupRenderProxy (715323), w
`entMeshComponent::CreateRenderingProxy` 7152c8, poprzedzający
CreateProxy 715379. W tym callerze RDI przechowuje komponent, a init jest
w RSP+40h. Przy konstruktorze pasywnie odzyskujemy rzeczywisty caller
71537e przez RtlVirtualUnwind i wymagamy identycznego komponentu, init
i wątku ze setup. Nie dodano detouru funkcji CreateRenderingProxy.
Weryfikacja PE, prologu i callsite jest warunkiem gotowości owner API2.
Generacja proxy jest niezależna od limitu subskrypcji (4096).
Przy odczycie mapy i walidacji generacji ponownie sprawdzamy aktualnego
właściciela komponentu. Etykieta zależy od rzeczywistej encji NPC, nie
od nazwy siatki lub shadera. Statyczny komponent jest wyłączony z dowodów
world/palety skinningu. Wspólny resolver etykiet obsługuje obie maski ID
i replay. Log zakończenia sesji podaje liczbę rejestracji statycznych
i odrzuconych zakresów konstrukcji dla encji. Odbiór w grze pozostaje
konieczny, w tym przypadki wyposażenia na osobnych encjach lub innych
ścieżkach proxy, które wymagają własnego dowodu właściciela.

Weryfikacja poza grą: na D3D12 WARP zarejestrowano 163840 faktycznych
slotów RTV ze znanym zasobem, w trzech stertach, po czym wymieniono
opis i zwolniono źródło. Wszystkie jego kopie stały się niedostępne,
a nowy zasób zachował własną tożsamość. Zwolnienie stert odzyskało
pojemność. Sprawdzono odmowę ponad budżetem i następnie przyjęcie sterty
1 048 576 slotów po zwolnieniu pozostałych stert, łącznie z zapisem
ostatniego slotu. Sprawdzono rzeczywiste zakładanie/odpinanie hooków urządzenia,
wywoływanie oryginalnego CreateDescriptorHeap, CreateRTV/CreateDSV,
CopyDescriptors i CopyDescriptorsSimple, zachowanie slotu CreateSampler,
rewizje i zmianę widoku przy żywej poprzedniej obserwacji, wygaszenie
DSV i odrzucenie przywrócenia uchwytów z innej klatki. Statyczne bajty
PE 2.5 odpowiadały nowym kontrolom. Osobny test Windows x64 z funkcją
assemblerową i realnym unwind potwierdził odzyskanie właściwej ramki
oraz odrzucenie niezgodnego komponentu, init, wątku, braku setup i callera.
Test mapy właścicieli objął zmianę właściciela, potwierdzone przejście do
skinningu, zakończenie życia proxy i ponowne użycie adresu z nową generacją.
Przeprowadzono dwa przeglądy kodu, w tym ścieżek wiązania i właściciela.
Gry nie uruchamiano. Kolejna próba powinna zestawić `allocated_slots`,
`entry_limit`, `npc_skip_target_snapshot` i pokrycie obu masek podczas
dłuższego nagrania z widocznym statycznym wyposażeniem.

#### Odbiór nagrania 0.36.22 w grze (20 grudnia, 16:11–16:18)

110 prób przyniosło 102 zapisy i 8 odrzuceń. Rejestr zarezerwował do
67590 slotów RTV i 1540 DSV. Aktywne wpisy w snapshotach nie przekroczyły
1025 RTV i 54 DSV, a 219 stert DSV zwróciło pojemność. Wszystkie liczniki
ograniczeń/błędów rejestru oraz pominięcia `target_snapshot`, RTV/DSV
`unobserved` i `heap_unknown` wynosiły zero w zapisanych klatkach.
Nie powtórzyło się `no_tagged_draw`. Sześć odrzuceń ID miało powód
`variant_unsupported`, w tym pięć z zerem widocznych NPC w próbie
wstępnej. Dwie pozostałe próby odrzucono z powodu niepełnej pozy.

Właściciele instancji obejmowali 19 siatek statycznych z katalogu
`entMeshComponent`, w tym 15 akcesoriów głowy. Siatkę poprzednio
pomijanych słuchawek `fde3cf9861d1604e` zaobserwowano w ośmiu klatkach
u dwóch NPC. W pięciu widocznych przypadkach nagrano replay tego
komponentu i ID pokrywało dokładnie piksele replay właściciela zarówno
natywnie, jak i po DLSS. Powiększenia potwierdzają oznaczenie słuchawek
w kilku czytelnych ujęciach. Okulary nadal mają pewne lokalne braki,
w szczególności w replay materiałów nieobjętych dotychczasową kwalifikacją.

Zachowano wszystkie 1569 wystąpień dodatnich etykiet z replay w obu
maskach ID i nie stwierdzono konfliktów dodatnich etykiet. Wspólny obszar
to 99,77% dodatnich pikseli replay w obu domenach. W czterech klatkach
widoczne są punktowe ubytki ubrań, częściowo obecne w natywnym RGB.
Piksele różnicy mają ID zero, a kontrola głębi odrzuciła zbyt mało
pikseli, aby je wyjaśnić. Źródło nie jest jeszcze rozstrzygnięte. Osobno
w 16:14:09 brakujące piksele twarzy NPC 2033 mają status unknown,
a jego siatka głowy `h0_131_ma_l__middle.mesh` odpowiadała jedynemu
NPC draw `variant_queued` tej klatki. Odbiór nie oznacza pełnej
kwalifikacji materiału do datasetu.

Raport i porównania 0.36.22 (`reports/maski-2026-12-20-03622/raport.md`)

### 0.36.23 / cvdc.62 — przygotowanie PSO, oprawki i diagnostyka pokrycia

Analiza nagrania 0.36.22 identyfikuje osobno wygaszanie LOD w czterech
ubytkach ubrań, odrzucanie nieblendowanej klasy wave-only w replay oraz
oczekujący wariant twarzy NPC 2033. Wewnątrz maski replay 11 086 z 11 091
brakujących pikseli odpowiadało ciemnym punktom RGB native. Wzór miał
okres 64 px, zgodny z operacją discard w DXIL GBuffer i depth prepass.
Wszystkie cztery NPC przeszły z proxy na szczegółowe siatki. Zapisane
wartości nie rozstrzygają indywidualnie, czy zerowy tag pochodzi z clear
czy z drawu tła. Analiza przyczyn (`reports/maski-2026-12-20-03622/przyczyny-ubytkow.md`)

Przy rejestracji PSO host przyjmuje kwalifikujący się układ
INSTANCE_SKINNING_DATA jako wskazówkę priorytetu przygotowania. Wcześniejsze
źródła trafiają do kolejki słabych referencji ograniczonej do 32768 wpisów.
Na klatkę obsługujemy maksymalnie osiem wstępnych zleceń klasy postaci,
sześć hair i dwa zwykłego GBuffer. Limity kolejki wynoszą odpowiednio
12, 16 i 8, a cache 960, 1024 i 896 wpisów. Zlecenia z przechwycenia
mają pierwszeństwo. Wstępne zlecenie postaci/hair może zastąpić gotowy
zimny wariant po 240 klatkach bez obserwowanego użycia/zlecenia, wyłącznie
po dotychczasowej kontroli ukończonego fence. Zwykła spekulacja GBuffer
nie opróżnia gotowych pozycji. Worker nadal wykonuje pełną kwalifikację
PSO i DXIL. Rejestr przygotowania obejmuje pierwszy i ostatni stan w
stage, czas zlecenia/kompilacji, histogram wyników prewarm, promocje,
ewikcje, rzeczywiste przygotowane i instrumentowane drawy. Pojemność
diagnostyki jest ograniczona do 2048 PSO i dotychczasowego budżetu CPU.
Nieobserwowany stan nie jest dowodem błędu kompilacji. Przy oczekującym
drawie kandydata NPC kolektor może ponowić klatkę dwukrotnie, bez blokowania
renderera, w pierwotnym limicie pięciu sekund. Jeżeli zbieramy pozę, całe
przechwycenie zaczyna ponownie próbę wstępną z nową obserwacją po
bezpiecznym zwolnieniu poprzedniej. JSON57 zachowuje numery ponawianych
klatek, a istniejąca reguła odrzucenia niekompletnej pozy nadal obowiązuje.

Replay rozszerza się o kwalifikację `opaque_wave_class` (mask API8).
Materiał `multilayered` o PS `d11daf58…` i VS `33f2a6f8…` był wcześniej
pomijany z powodu zerowej kwalifikacji, zwracającej mylący reason geometry.
Teraz worker współdzieli analizę DXIL z ID. Wymagamy VS z clip distance,
PS z pojedynczym WaveActiveBitOr, bez discard, SV_Depth/SV_Coverage, UAV,
early depth i nieznanych flag. Pełny PSO ma cztery oczekiwane cele GBuffer,
D32S8, pojedynczą próbkę, brak blend i logic op, GREATER_EQUAL, stencil
ALWAYS lub wyłączony, właściwy układ INSTANCE_TRANSFORM. W replay
zapis do prywatnego DSV jest włączony niezależnie od źródłowego DepthWriteMask.
Oryginalny PS pozostaje niezmodyfikowany, z niepowiązanymi celami koloru.
Na draw wymagamy jednoznacznego GBuffer przed kopią native, znanej listy,
root/topologii/viewportu/scissor, pełnych formatów i extentów powiązanych
RTV/DSV oraz tożsamości źródłowego PSO. Tożsamość DSV klasy porównujemy
z zasobem źródłowym kopii native również przy finalnym readback, niezależnie
od kolejności nagrywania przez workery. Niezgodny dowód odrzuca zrzut.
Brak kwalifikacji raportujemy jako `shader_not_qualified_for_replay`.

Na RTX 4070 Ti wykonano 16 scenariuszy A/B z oryginalnymi parami gry
`33f2a6f8…/d11daf58…`, `a899cba0…/d11daf58…` dla źródłowego DepthWriteMask
ALL i ZERO (w drugim przypadku z odpowiednim depth prepass). Użyto
produkcyjnego klasyfikatora, deskryptora replay i modyfikacji ID. Porównano
22 118 400 bajtów GBuffer, D32 i S8. Wszystkie były identyczne bitowo.
Clip distance wyłączyło 5392 piksele na parę, occluder 1176, a odczyt
głębi widocznych fragmentów i ID różnił się o 0 ULP. Kontrole negatywne
blend i depth ALWAYS zostały odrzucone. Debug layer rejestrowała oczekiwane
ostrzeżenia o niepowiązanych kolorach prywatnego replay i odmiennym clear
fixture. Test nie jest potwierdzeniem pełnego pokrycia w silniku gry.

Raw fragment API3 zachowuje sentinel 0x40000000 (float32 2.0) w drugiej
składowej clear R32G32_UINT. Potwierdzono go na GPU w 335616 pikselach tła.
Legacy API2 nadal zwraca zero głębi dla pierwotnie wyzerowanych pikseli.
JSON57 dla etykiety replay dodatniej rozdziela raw zero-clear, obserwowane
zero z ważną zgodną/inną głębią, niepoprawną głębię i raw unknown. Dla braku
zero testuje przesunięcia 63, 64 i 65 px wewnątrz tej samej etykiety w osi X
i Y. Podaje liczbę porównań i powtórzeń, bez automatycznego rozpoznawania LOD.
Post podaje liczbę zer przeniesionych z piksela native opisanego przez replay
i ich zgodność głębi. Nie wypełniamy braków przez interpolację ani na podstawie
samej periodyczności. Exact wartości cb0/cb7 i tożsamość t67 przy draw nadal
wymagają osobnego dowodu GPU, jeżeli będzie potrzebne rozróżnienie przebiegów.

Użytkownik uzgodnił, że także przezroczyste szkła należą do NPC jak ubranie.
W nowej analizie wybranych shaderów zaobserwowano 3010 drawów distortion
na 102 klatkach w rank54 (D32S8, ten sam zasób co native) i 2642 drawy
transparent na 93 klatkach w rank56 (D32, inny zasób). PS distortion ma
zapisy UAV. Read-only transparent ma blending i dwa discard przed wieloma
operacjami wave; istniejący parser klasy ID nie dopuszcza takiego układu.
Nowa diagnostyka JSON57 `transparent_equipment` zachowuje do 4096
przypisanych zakresów z jednoznacznych grup Transparents i
HologramDepth_and_Distortion, rank i relację do native copy, stany PSO,
rzeczywisty DSV, format, rozmiar, flagi widoku i jawnie zaobserwowany stan
na tej samej liście. Nie wykonuje dodatkowego drawu ani zmiany głębi.
Metoda następnego etapu wymaga kwalifikacji read-only transparent z
udowodnionym zachowaniem discard, prywatnego przebiegu porównanego względem
rzeczywistej głębi D32 transparent w chwili drawu, osobnej warstwy widocznych
fragmentów oraz sprawdzenia zgodności jej domeny przy native/post. Nałożenie
widocznego szkła uzupełni ID jego właściciela, a niejednoznaczność między
właścicielami zostanie jawnie oznaczona. Sama obecność siatki lub równość
hasha nie potwierdza pikseli. Obecne wydanie rejestruje diagnostykę potrzebną
do tego etapu, bez publikacji nieweryfikowanej maski szkła.

Gry nie uruchamiano. Odbiór powinien obejmować pierwsze szczegółowe twarze
po LOD, oprawki okularów, równoczesny zapis obu masek i szkieletów podczas
ponowień oraz pola `preparation`, `replay_coverage_difference` i
`transparent_equipment` w capture.json.

Weryfikacja kodu kolejki na izolowanym workerze z modelowanym wynikiem
kompilacji sprawdziła rejestrację źródła przed włączeniem przygotowania,
obsługę kolejki, zapis cyklu przygotowania, powtarzane drawy tego samego
PSO, odrzucenie odczytu innej klatki i wybór zimnego wpisu tylko po
odpowiednim fence. Próba produkcyjnego resolve na syntetycznych tablicach
sprawdziła rozróżnienie czterech rodzajów zer, surowe unknown, okres 64 px
oraz zachowanie dotychczasowej kontroli głębi i konfliktu etykiet. Niezależny
review wykazał potrzebę nowej próby wstępnej po zamknięciu watch skinningu
oraz ścisłego powiązania DSV i rank z native copy. Oba problemy poprawiono
i powtórnie przejrzano. Próba ponowienia z pozy wymaga odbioru w grze.

### 0.36.24 / cvdc.63 — kwalifikacja GBuffer i pełny cykl przygotowania PSO

Poprawki realizują ustalenia review 0.36.23 (`reports/review-0.36.23.md`).
Mask API9, renderer ID API5, prewarm API3, diagnostyka wariantów v4,
przygotowania v2 i transparent v2 dopisują funkcje z zachowaniem rozmiarów
dotychczasowych wierszy ABI. JSON58 zachowuje nowe informacje; kolektor
wymaga ścisłej zgodności buildu hosta.

Test GPU na RTX 4070 Ti objął trzy rzeczywiste pary czterocelowego
GBuffer z discard przed WaveActiveBitOr (PS `be6817ac…`) oraz dwie pary
trzycelowego GBuffer bez discard (PS `6797874c…`). W 42 scenariuszach
porównano 52 752 384 bajty oryginalnych GBuffer, głębi D32 i stencil S8.
Wszystkie były identyczne bitowo, 240 976 dodatnich etykiet miało zgodny
dowód pokrycia i prywatnej głębi. Uwzględniono DepthWrite ALL/ZERO,
clip distance, checker discard, zróżnicowanie wave i zasłonięcie.
Negatywne próby rzeczywistych potoków z zerowymi zapisami RTV oraz
samym velocity, nietypowym rate strumienia per-instance i deklarowanym
SV_InstanceID potwierdziły odmowę kwalifikacji. Sprawdzono sygnatury
DXBC ISGN i DXIL ISG1. Identyfikatory wszystkich pięciu par i wyniki
testów zapisano w manifeście `UPSTREAM.json`. Kwalifikacja w runtime
opiera się na klasach, kodzie i stanie PSO oraz faktycznych wiązaniach.

Mapę etykiet native zamrażamy dla wszystkich zarejestrowanych NPC w
momencie uzbrojenia. Typ encji spoza mapy sprawdza pasywny cache RTTI
przygotowany na wątku gry. Jedynie udowodnione non-NPC otrzymuje tag tła.
Obserwacja skinningu nadal ma konserwatywny zbiór kandydatów i własne
budżety. Zbiór wymaganych adnotacji jest sumą dodatnich etykiet z replay
post i kontrolowanego głębią ID post przy wybranej masce ID. Przy ID
native oraz pozie obliczamy widoczność post wewnętrznie. Brak wymaganych
kości u końcowo widocznego NPC powoduje odrzucenie całego zrzutu.

Przygotowanie analizy replay-only i kompilacji ID ma osobne tryby i
diagnostykę. Retry obejmuje także przejściową presję kolejki oraz slotów
cache, przy zachowaniu terminu i limitu dwóch ponowień. Zmiana trybu
nie przeznacza pamięci na wariant ID przy samym replay. Rejestr PSO
zwalnia wygasłe źródła po zakończeniu pracy workera. Marker generacji
i obserwator COM na obiekcie źródłowym chronią także ścieżki replay,
skinningu i kamery. Obserwator nie przypina źródła, a host przypina
swój moduł przed instalacją jego vtable. Wygasłe źródła odkładają
klony do retire. Metadane potoku używane przez journal głębi znajdują
się na bieżącym obiekcie D3D, dzięki czemu historyczny wpis census nie
potwierdza fałszywie stanu po ponownym użyciu adresu.

JSON58 dodaje pełną macierz rozbieżności raw/resolved/post, konflikty
właścicieli, niejednoznaczność i rzeczywiste maski zapisu RTV. Transparent
v2 zapisuje status grafu, liczby zakwalifikowanych węzłów, stan i parametry
subresource DSV, flagi draw i owner, zakres instancji oraz maski RTV.
Ustalona własność widocznej geometrii szkła wymaga nadal dowodu D32
transparent i synchronizacji przed kompozycją native/post.

Weryfikacja poza grą obejmowała rzeczywisty D3D12 WARP ze 128 źródłowymi
PSO (marker, odrzucenie starej generacji, odzyskanie wyłącznie wygasłych
wpisów i retire klonu), izolowany worker harmonogramu z realną próbą
WARP i testy CPU kodu resolve, macierzy, widoczności i serializacji JSON.
Dodatkowy przegląd objął budżety rejestracji, cykl życia modułu i
integrację wywołań. Odbiór w grze 2.5 pozostaje do wykonania, szczególnie
przy pierwszej widoczności szczegółowej twarzy, oprawkach oraz dłuższym
nagraniu obu masek i adnotacji. Gry nie uruchamiano.


### 0.36.25 / cvdc.64 — depth prepass, źródła animacji i diagnostyka pokrycia

Host rozwija przypiętą bazę 0.6.0 i zachowuje prefiksy dotychczasowych
API. Mask API10 dodaje `RG_MASK_SHADER_DEPTH_CLASS` oraz sufiks
`coverage_diagnostics` (API1), z osobną flagą finalnego przechwycenia.
Kolektor wymaga dokładnego buildu cvdc.64 i zapisuje JSON59.

Kwalifikacja dynamicznego replay obejmuje teraz 3RT z discard i wave.
Osobna bezkolorowa klasa DepthPrepass wymaga zapisującego DSV GE,
audytowanego oryginalnego PS bez efektów ubocznych, stencil ALWAYS
oraz podziału instancji bez zmiany semantyki. DSV musi być rzeczywiście
związany w jednoznacznym węźle przed native copy, z potwierdzonym stanem
DEPTH_WRITE, i odpowiadać końcowemu zasobowi głębi. Replay zapisuje
geometryczny dowód widoczności. Zgodność z RGB wymaga dalszej oceny.
Blended material jest analizowany asynchronicznie na żądanie diagnostyki.

Odczyt rzeczywistych właścicieli z próby wstępnej jest niezależny od
szczegółowych zapisów diagnostycznych. Watch uwzględnia zgodną generację
NPC w sumie kandydatów i rzeczywistych drawów. Retry przy outside scope
przekazuje wyłącznie tożsamość i uruchamia nową próbę wstępną. Zachowuje
pierwotny termin, wspólny limit dwóch prób i kompletny szkielet dla każdego
końcowo widocznego NPC. JSON59 zawiera mapy zakresu także przy zwykłym
zapisie pozy.

Coverage API1 przechowuje do 4096 zakresów i wynik ich replay, status
blended, stan RTV/DSV i dynamiczne wartości OM. Scope grafu obejmuje
DepthPrepass, GBuffer, PostGBufferOverrides, Transparents i distortion.
MaskDetails pozwala na 32 kopie stałych ditheringu i ewentualnie wybranej
warstwy 64×64 t67. Kopia CBV zachowuje rzeczywiste wiązania, drugi dispatch
korzysta z prywatnego odtworzonego SRV na podstawie żywego opisu, z dowodem
PSR+NPSR wszystkich 64 możliwych warstw, pinu, markera i rewizji. Każdy
niepotwierdzony warunek ma własny status. Brak stanu tekstury nie blokuje
kopii samych stałych. Dane są bitowymi słowami float32, a źródło pozostaje
w swoim stanie. Budżet GPU to 4 MiB alokacji scratch i jedna sterta 64 KiB.
Nowa diagnostyka nie uruchamia się w wewnętrznej próbie wstępnej.
MaskDetails wraz z ID zachowuje też kompaktowe surowe tagi
`npc_renderer_id_raw.dds` przed resolve (R32G32_UINT), pod kontrolą
budżetu obrazów i dysku. JSON podaje dostępność pliku.

Audyt transparent odtwarza rzeczywisty holder aktywnej prośby RTUse na
podstawie układu 2.5. Porównuje żywy resource z DSV przy draw i rozpoznaje
stan przy jawnej barierze lub osobnej opcjonalnej próbie odroczonej.
Limit czterech takich prób nie zużywa slotów obowiązkowego audytu głębi.
W JSON59 pozostają też odrzucone próby bez przydzielonego ID dowodu.
Kompozycja transparent oczekuje na rzeczywisty dowód domeny koloru i D32,
finalnego zasłonięcia oraz przeniesienia native→post.

Weryfikacja poza grą obejmowała 42 scenariusze GPU cache 2.5 dla GBuffer,
DepthPrepass i blended, 144 scenariusze hologramu oraz osiem dwustopniowych
kopii stałych i t67 z kontrolą przywróconego stanu graficznego i compute.
Testy bitowe wykonano na RTX 4070 Ti. WARP potwierdził cykl życia
rejestru SRV i rzeczywiste hooki COM dynamicznych stanów OM. Kontrole CPU
objęły właścicieli i generacje watch, prośby holdera oraz kontrakt JSON.
Wyniki wraz z otwartymi punktami odbioru opisano w
`reports/review-0.36.25.md`. Gry nie uruchamiano.

### 0.36.26 / cvdc.65 — wiązania materiałów, t67 oraz rzeczywisty D32

Host nadal opiera się na tej samej wersjonowanej bazie 0.6.0.
Mask API11 zachowuje dotychczasowe prefiksy. Coverage API2 dopisuje
osobny getter i rozszerzone wiersze z pozostawieniem API1, jego rozmiaru,
filtrowania grup, liczb i indeksów dither. Kolektor weryfikuje dokładny
build i zapisuje JSON60.

Zidentyfikowane statycznie źródło t67 to `bluenoise_64_rg.texarray` z
64 warstwami 64×64, format DXGI11. `renderer_id_probe` przechowuje
kompaktowe, zarezerwowane sloty rzeczywistych żywych stert CPU i widocznych
dla shaderów. Kopie mają osobną rewizję i udział w metadanych źródła;
ewidencja 3M slotów (48 MiB) oraz osobne limity 4096 źródeł noise i
65536 widoków materiałowych zapobiegają mnożeniu pełnych opisów przez
kopie do pierścienia. Wygaśnięcie zasobu unieważnia każdy slot. JSON60
odróżnia nieznaną stertę, nieobserwowany slot, niepoprawny typ, copy,
zwolnienie, limit, tożsamość i stan. Zmiana rewizji do readback blokuje
dowód, także przy zachowanej kopii prywatnej.

`DeferredDecals` i `Hair_Opaque` mają własne zakresy coverage w
zatwierdzonym grafie typu 1. `native_id_shader` rozpoznaje strukturalnie
3RT metal_base, decal z bias 838, sparse emissive oraz odrębne hair
basecolor i hair solid. Asynchroniczny worker analizuje dokładny DXIL
także bez ditheringu, a statyczne bezpośrednie odczyty t8/t10/t33/t74/t67
mają osobną maskę. Powiązanie SRV przy realnym drawie obejmuje opis,
żywy zasób, rewizje, pochodzenie kopii i stan. Pasywny audyt znanych
tagów 8ad21348, 1f9c77e5 i 8a85545a porównuje holder do rzeczywistego SRV.
Nie utożsamia samej zgodności zasobu z wpływem na późniejszy materiał.

Nowa kwalifikacja VS-only obejmuje wszystkie puste etapy PS, także
historyczne warianty. Private depth prepass zachowuje VS i jego clipping,
bez koloru i bez wpływu na stencil sceny. Brak materialnego dowodu
uniemożliwia merge samodzielnej geometrii do maski. JSON60 rozróżnia
gotowość klasy, rzeczywiste nagranie prywatnego drawu i zgodność DSV z
końcowym native depth. W nagraniu 0.36.25 zarówno 114 wcześniej pominiętych,
jak i 251 wcześniej obsługiwanych zakresów no-PS miało udany replay
materialny tej samej siatki i właściciela. Sprawdzono cztery rzeczywiste
VS na GPU, bez rozszerzenia list hashy do egzekwowania kwalifikacji.

`render_flow` identyfikuje właściwy D32 i kolor na podstawie
udowodnionej ścieżki native aktywnego holdera oraz pasywnego unwind ramki
SetRenderTargetsMain i settera DSV. Zachowuje zaakceptowane RTUseBegin
z właściwego Main, generację, holder, native texture ID i rewizję actual
OM. Wielokrotność legalnego Begin/End innego tagu nie blokuje D32.
Zagnieżdżenie, utrata lifetime, zły callsite, odmowa holdera, DSV,
kolor i zły Begin mają rozdzielone statusy. Każdy nowy OM, Reset,
ClearState, bundle, render pass i alias unieważnia odpowiednie
wcześniejsze poświadczenia.

`material_probe` rejestruje w MaskDetails maksymalnie cztery dowody ROI
do 64×64: dwa decal, jeden hair basecolor, jeden transparent. Badane są
rzeczywiste materialne RTV i oryginalny draw, bez powtórzenia jego PS.
Wymagana jest jawna obserwacja RENDER_TARGET, pojedynczy audytowany COM
draw, pełne dopasowanie właściciela, listy, generacji, PSO, graph member
oraz aktualnej i zamrożonej OM. Przy prywatnych frozen RTV/DSV zachowujemy
ich własną obserwację i rewizję, niezależną od oryginalnych CPU slots.
Kopie RT wracają do dokładnego stanu, bez zmiany OM. Nieskończone lub NaN
komponenty half są rozróżniane, ±0 nie zmienia widocznego RGB. Budżet to
do 3 MiB committed readback i upload, z markerami obu faz i fence. Mapy
ROI mają osobne statusy i liczniki; nie służą domykaniu maski.

W przypadku D32 z potwierdzonym holderem, kolorem, read-only DSV oraz
jawnym DEPTH_READ i NPSR, opcjonalny prywatny dispatch odczytuje dokładne
bity float32 przed i po drawie. Wymaga rzeczywistego R32_TYPELESS i
kompatybilnego SRV R32_FLOAT. Zachowuje stan, OM i wszystkie znane root
tables; raw setters oraz callback restore nie modyfikują trackera.
Osobny limit do 1 MiB obejmuje GPU outputs, dwa markery odczytu i
osobne statusy. Kolektor porównuje oba D32 ROI z zachowaną native depth
bitowo. Zgodne dodatnie głębie mogą zostać porównane z post przy
identycznym mapowaniu nearest i istniejącym DepthAgrees. Porównanie
dotyczy zmienionych pikseli i zachowuje jawne clear0. Nie dowodzi
przeżycia wkładu po późniejszych zapisach ani ground truth DLSS.

Testy poza grą opisano w `reports/review-0.36.26.md`. Odbiór rzeczywistych
wiązań i końcowej widoczności materiałów wymaga nagrania 2.5. Gry nie
uruchamiano.

### 0.36.27 / cvdc.66 — rejestr SRV i tożsamość rzeczywistej sterty

W 185 przechwyceniach 0.36.26 wszystkie 1890 odczytów t67 i 10 196
obserwacji t8/t10/t33/t74 zgłosiły `heap_unknown`. Jednocześnie każdy
zrzut zawierał potwierdzony GPU odczyt t0 włosów, korzystający z tych samych
hooków CreateSRV/CopyDescriptors i przeliczenia uchwytu GPU na CPU. Liczniki
RTV/DSV potwierdziły wczesne podłączenie hooków. Zatem nie udało się
powiązać faktycznie związanego obiektu z wpisem rejestru SRV; poprzedni
status obejmował wiele możliwych szczegółowych przyczyn, bez ich liczników.

Lookup t67 i materiałów otrzymuje rzeczywisty obiekt shader-visible heap
z `auditTable` oraz urządzenie z natywnej listy po unwrap Streamline, tak
jak działający odczyt OM. Rejestr sprawdza właściciela COM sterty, zakres
i stride, identyczność i żywy marker sterty. Gdy sterta nie była wcześniej
zarejestrowana, może zarejestrować jej aktualny żywy obiekt, pozostawiając
wszystkie niezaobserwowane sloty nieznane. Ponowne pozyskanie budżetu
przy żywej stercie umożliwia rozpoczęcie ewidencji nowych mutacji.

Niezależna rejestracja obu stałych pul gry 2.5 odbywa się w istniejącym
hooku GpuApi::InitDevice, synchronicznie po pomyślnym powrocie oryginału.
Weryfikujemy instrukcje init obu pul i ich tworzenia, kod ustawienia flagi
gotowości, aktualny obiekt urządzenia i rzeczywiste deskryptory stert.
CPU pool ma 0x28000 slotów, ring 0xdc240+0x18000, czyli 1 000 000 slotów.
Na znanym urządzeniu upewniamy się, że jego rzeczywista tablica COM jest
hookowana. Obserwacja używa uchwytów silnika w potwierdzonym zakresie
żywotności inicjalizatora; zwykłe hooki zapisów i kopii nie dereferencjują
globalnych struktur silnika. Wcześniejsze, nieznane sloty zachowują status
braku dowodu.

Na t67 pinujemy rzeczywistą stertę źródłową przy rejestracji kopii GPU.
Po fence wymagamy tej samej żywej sterty, rewizji kopii i oryginalnego
widoku, zasobu i statusu kopii. Nadal obowiązują stan wszystkich warstw,
oryginalna mapa komponentów SRV, marker i poprzednie warunki restauracji
graphics/compute. Pin zwalniamy przez retire. Nie zmieniamy oryginalnego
discard, masek ani tolerancji głębi.

Host cvdc.66, mask API12, coverage API2, JSON61. Sufiks hosta
`srv_registry_diagnostics` (v1) podaje jawne statusy rejestracji podczas
InitDevice oraz liczniki pochodzenia i odmów rejestracji, wykorzystania
budżetów, żywych widoków, zapisów, kopii i odczytów. JSON61 zapisuje
je w `coverage_diagnostics.srv_registry` ze wskazaniem, że stanowią sumy
sesji w momencie readbacku. Poprzednie prefiksy API pozostają zgodne.
Szczegóły testów i review w review 0.36.27 (`reports/review-0.36.27.md`).

### 0.36.28 / cvdc.67 — konflikty stert, VRAM i VRS

W nagraniu 0.36.27 z 62 prób zapisano 18. Rejestr raportował 26 900
odmów nakładających się zakresów. Wszystkie próby odczytu t67 i 2046
wiązań tekstur materiałowych nie otrzymały potwierdzonego widoku.
43 próby nie uzyskały certyfikatu DLSS po wyniku Streamline 39.

Rejestr SRV zachowuje odrębne sterty COM oraz prywatny marker cyklu
życia każdej puli. Zakresy o różnych resztach względem stride nie
dzielą slotów. Nawet przy równych tokenach można odczytać rzeczywistą
stertę powiązaną z GPU, jeżeli jej slot ma dowiedzioną historię.
Nierozstrzygnięta mutacja unieważnia wyłącznie pasujące sloty.
CopyDescriptors ma źródło ze sterty CPU-only. Przy jednoznacznie
potwierdzonej mutacji zachowujemy zapis pozostałych stert, także przy
kopii CPU→visible o równych tokenach.

W przypadku dokładnego konfliktu slotów dodatkowy dowód celu może
pochodzić z dwóch audytowanych miejsc gry 2.5. Powrót 3473b5
dotyczy CreateShaderResourceView, 335e8f dotyczy CopyDescriptors tabeli
graphics. Zapis instrukcji i danych unwind, tożsamość bieżącego alokatora,
ticket puli opublikowany po InitDevice oraz rzeczywiste parametry muszą
być zgodne. Pasywny unwind ani odczyt lokalnych wartości nie wykonują
funkcji gry. Docelowy ticket po zakończeniu wywołania weryfikujemy
ponownie. Nieczytelny lub utracony dowód nie pozwala zastąpić puli.
Testy lokalnego PE i syntetycznych ramek weryfikują pozytywne i
negatywne ścieżki; faktyczne wywołanie callsites w grze pozostaje do odbioru.

Późna rejestracja może ujawnić historyczną kolizję. Rejestr zachowuje
ograniczoną historię rekordów CPU, także kopii tranzytowych. Epoch
powiązany z capture odwołuje wcześniejsze niepewne twierdzenia o SRV
i t67, również w starym coverage API. Lookup depth t0 w ModifyDepth
i HairFullscreen korzysta z dokładnego rejestru oraz dedykowanego
limitu widoków depth. Zachowujemy dotychczasowe warunki widoczności,
stanów, formatu, proweniencji shaderów i odczytu GPU.

Streamline 2.14.1 zwraca przy utracie budżetu VRAM eWarnOutOfVRAM
(39). Ścieżka w lokalnym sl.common.dll potwierdza ostrzeżenie po
kontroli budżetu sterownika. Przed ponowną alokacją czekamy pasywnie
na watermark faktycznego reap z poprzedniego przechwycenia oraz
przy anulowaniu na wygaszenie palet. Bramka nie przedłuża bez końca
próby. Log rozdziela ostrzeżenie, inne błędy Evaluate i odczyty
budżetu. Projekcję nadal potwierdza wyłącznie wcześniejszy pełny
dowód, obejmujący poprawne Evaluate.

W klatce 25430 wszystkie 4796 pikseli różnicy maski replay/ID NPC 1992
mają surowy clear RTV ID i ważną głębię. Na RTX 4070 Ti przeprowadzono 32
scenariusze A/B na rzeczywistych parach VS/PS z cache 2.5.
Przy tym samym VRS potwierdzono bitową zgodność 4RT/D32/S8 i zakresów
ID/replay. Różne stopy VRS prepass i GBuffer wytwarzają 1609–1630
niezapisanych tagów przy 2×2. Sam prepass nie dowodzi końcowej
widoczności geometrycznego piksela. Przydział 32 prób ditheringu
obejmuje teraz rezerwę ośmiu dla obu grup. Pasywne hooki COM List5
zachowują informacje o bazowej stopie, combinerach i obecności
obrazu VRS. Treść obrazu pozostaje nieodczytana, więc efektywna
stopa ma jawny brak potwierdzenia.

Mask API13, JSON62. Registry v2, watermark retirement i coverage VRS
API1 są osobnymi sufiksami zachowującymi poprzednie prefiksy. Wyniki
testów i review 0.36.28 (`reports/review-0.36.28.md`) oraz
analiza ubytków (`reports/maski-2026-12-21-03627/analiza-03628-maski.md`).
Odbiór rzeczywistych stanów t67/VRS, skuteczności bramki pamięci i
etykiet obu masek wymaga kolejnego nagrania 2.5. Gry nie uruchamiano.

### 0.36.29 / cvdc.68 — tłum instancjonowany, t67, obraz VRS i CPU skinning

Nagranie 0.36.28 potwierdziło działanie rejestru SRV i bramki pamięci
GPU. Wszystkie 1914 prób t67 miały opis widoku, jednak odczyt danych
zakończył się statusem `state_unknown`. W 28 002 wierszach coverage
był związany obraz VRS. 40 ze 137 rozpoczętych prób nie zmieściło się
w budżecie CPU skinningu 256 MiB. Szczegóły utraconych postaci i
dotychczasowe pomiary zachowuje raport nagrania 0.36.28.

Właściciele pomijanych sylwetek z Black Sapphire pochodzą z systemu
animowanego tłumu `entInstancedAnimationComponent`. Audyt 110 szablonów
paradise i 42 inst_club wykazał 1249 sklasyfikowanych komponentów i 863
unikalne klucze z siatką, AnimSet, próbką animacji, nazwą komponentu
źródłowego i klasą encji. Klucze są w `instanced_crowd_catalog.hpp`.
Manifest odnotowuje sumy źródeł i katalogu. Zgodnie z decyzją użytkownika
widoczny tłum z tego katalogu wyklucza całą próbę przy zbieraniu danych
NPC. Zapis jego maski i szkieletu zostaje odłożony. Identyfikacja żywego,
przypiętego komponentu i rzeczywistej siatki następuje przy oryginalnym
drawie. Surowe tagi tła mają ustawiony bit 31, tag tłumu dodatkowo bit
30. Stare API ID normalizują oba rodzaje tagów do tła. Nowy getter
owner-raw API4 oraz jego dowód głębi mogą udokumentować również klatkę
bez dodatnich, klasycznych etykiet NPC, nie zmieniając jej statusu w
dotychczasowym API. Wymagany jest skuteczny readback, dowód grafu,
marker, fence, wspólny zasób D32 i bitowa równość dodatniej głębi
każdego piksela będącego dowodem odrzucenia. Log i licznik serii
wyróżniają `ExcludedCrowd`. JSON zapisuje stan filtra, zakres
obserwacji i liczniki braku inventory. Brak dowodu może pozostawić
materiał do kwalifikacji offline. Filtr obejmuje audytowane systemy
tłumu i przebiegi obsługiwane przez instrumentację ID, a nie wszystkie
typy ciał w grze.

t67 nadal wymaga rzeczywistego SRV, poprawnego opisu i pochodzenia
kopii. Lokalny odczyt wymaga znanego stanu wszystkich 64 warstw.
W razie braku zapisu w lokalnej ewidencji barier dodatkowa ścieżka
sprawdza dokładny, żywy zasób COM i unikalny klucz natywnego trackera
2.5, aktualny i pierwszy stan C0 dla całego zasobu, brak zmian aliasu,
split/enhanced oraz nieopróżnionych barier. Dowód wymaga jeszcze
rzeczywistej kolejności list prefix/body w ExecuteCommandLists,
markera, fence oraz ponownej kontroli holdera i SRV. Tekstura
z niepełną ewidencją ma jawny powód odmowy. Dither state API1
przekazuje osobne statusy warstw, flag i natywnego dowodu submission.

Obraz VRS jest rzeczywistym R8_UINT związanym przez List5. Kopia
GPU w pobliżu oryginalnego drawu przywraca `SHADING_RATE_SOURCE`.
Stan może pochodzić z lokalnej bariery lub z audytowanego settera
gry 2.5 (22f1390 i powrót COM 22f13fa) oraz natywnego trackera i
łańcucha submission. Odrębny marker jest zapisywany po oryginalnym
drawie. Mapy obejmują maksymalnie 32 próby, 65536 bajtów na próbę,
z limitami według przebiegów. Matryca każdego drawu zachowuje swoją
tożsamość i status. Obserwacja Enhanced Barrier przez rzeczywisty
slot 80 List7 blokuje dowód oparty na niepełnej historii barier.
Wyniki są ponownie weryfikowane pod koniec readbacku. Utrata dowodu
usuwa niezweryfikowany payload z JSON. Treść obrazu VRS oraz stopę
bazową i combinery zachowujemy jako informacje do diagnostyki.

Podniesiono oba limity CPU skinningu do 1 GiB. Budżet GPU to 256 MiB.
Kontrole epoch, przepełnień, kompletności, zwalniania i anulowania
pozostają aktywne. Limit nie stanowi rezerwacji całej pamięci przy
uruchomieniu gry.

Host cvdc.68, mask API14, JSON63. Testy GPU RTX 4070 Ti i WARP dla
t67, test GPU VRS na RTX 4070 Ti, test rzeczywistych hooków COM,
testy granic CPU, normalizacji tagów, odrzucenia i kontraktu klienta
zakończyły się poprawnie. Szczegóły oraz granice weryfikacji są w
review 0.36.29 (`reports/review-0.36.29.md`).


### 0.36.30 / cvdc.69 — przygotowane ciała, VRS i klasy Hair_Opaque

Owner raw API5 utrzymuje bit31 dla tagu tła oraz bit30 dla komponentu
wyłączonego z datasetu. Ten drugi obejmuje teraz zarówno instancjonowany
tłum, jak i przygotowane ciała. Kolektor wiąże go z klasyfikacją i
generacją właściciela w snapshotcie. Katalog 3023 kluczy pochodzi z 27
szablonów, 476 appearances i 429 potwierdzonych grup. Odrzucenie wymaga
bitowo zgodnej dodatniej głębi końcowego D32, przed publikacją plików.

Mask API15 dopisuje getter mask_material_recovery i flagę przechwycenia.
Dodatkowy UAV R32_UINT jest alokowany po obowiązkowych zasobach sparse,
z rezerwą na kopię sceny i w dotychczasowym budżecie. Pole w wpisu sparse
przechowuje niezależne bity głębi dodatkowego, pełnoczęstotliwościowego
przebiegu materiału. Resolve zachowuje normalną etykietę, wystawia osobny
dowód tylko dla unikalnego wspólnego właściciela z dokładną głębią. Klient
sprawdza tożsamość obu DSV, marker i fence, używa dowodu wyłącznie dla
surowego zero/clear, a wynik przechodzi zwykłą kontrolę post-DLSS.

Prywatny replay GBuffer wymaga pozytywnej kwalifikacji odczytowej pary,
bezpiecznego PSO i przywracalnego VRS. Dwa PASSTHROUGH ignorują wejściowy
obraz VRS podczas 1×1, potem wracają dokładne stare combinery/rate.
Prywatny draw omija hook diagnostyki materiału/VRS, aby nie rejestrować
podwójnego drawu ani nie wejść ponownie pod capture mutex. Kontrola
kopiowania stencil włosów odrzuca utraconą historię i aliasing.

Nowa klasa Hair_Opaque 3RT zachowuje konserwatywny SV_DepthLessEqual,
discard i warunek stencil. Klasa GBuffer z drugim discard zachowuje
oryginalne VS/PS i WaveActiveBitOr. Testy kwalifikują strukturę, nie
listę hashy. Trzy dokładnie zbadane shadery rozszerzają katalog
wyłącznie diagnostyki t67. Natywny odczyt t67 dopuszcza niezależny
first-use tracker przy dowodzie jego stanu i braku current entry,
śledzi też przyczyny odmowy 52–60. Sam global state lub flaga bypass
nie umożliwiają odczytu.

JSON64 opisuje recovery, właścicieli przygotowanych ciał i nowe klasy.
Wyniki sprzętowe i review są w review 0.36.30 (`reports/review-0.36.30.md`).
Gra nie była uruchamiana podczas przygotowania wydania.

### 0.36.31 / cvdc.70 — filtry sceny, Hair_Opaque 4RT i rzeczywisty upload t67

Mask API16 zawiera nowe sufiksy `renderer_id_empty_observation` (API1)
i `coverage_dither_uploads` (API1). Dither state API2 rozróżnia certyfikat
uploadu od bieżącego stanu zasobu przy drawie. Mask material recovery API2
zachowuje oryginalną stopę VRS. Legacy ID i jego dowód DSV mają dotychczasowe
znaczenie. JSON65 zapisuje odrębne wyniki dowodów, liczniki i statusy filtrów.

Hair_Opaque 4RT kwalifikuje się przez rzeczywisty PSO i audyt struktury
DXIL, w tym 2 lub 3 discard, zapis dokładnego SV_Position.z jako
SV_DepthLessEqual, EQUAL/KEEP oraz brak zapisu zewnętrznego UAV.
Zakwalifikowany wariant ID może dostarczyć gotowy dowód struktury replay
bez czekania na niezależną analizę materiału diagnostycznego. Split drawu
zachowuje zakres instancji, oryginalny VS/PS i prywatną płaszczyznę stencil.
GBuffer bez discard ma klasy wave i opaque solid po zweryfikowaniu kodu.

Dla VRS usunięto wymuszanie 1×1 i dodatkowy przebieg prywatny. Wspólny
merge zwykłego replay zapisuje odrębne bity głębi materiału przy oryginalnej
stopie i sprawdzonych powiązaniach GBuffer/DSV. Dodatkowy dowód etykiety
wymaga unikalności, dokładnych bitów dodatniej głębi sceny, zgodnego
właściciela, markerów i fence. W obrazie ID odzyskujemy jedynie raw clear
z pozytywnym dowodem. Piksela bez potwierdzonego materiału nie wolno uznać
za dowód widocznego materiału na podstawie samego prepass. Przy niepełnym
pokryciu pozostałych przebiegów zachowujemy klasyczną maskę jako osobną
obserwację i raportujemy `replay_only_raw_clear_unproved`.

Odczyt t67 ma dodatkowy tor w `noise_upload.cpp`. Zweryfikowany callsite
2.5 kopiuje pełny subresource z bufora uploadu na listę COPY. Obserwacja
zatwierdza faktyczny committed resource, jego generację, layout kopii,
pełne 64 warstwy oraz tę samą listę/submission na rzeczywistej kolejce.
Prywatny mirror wykorzystuje źródło oryginalnego uploadu, zapisuje marker
i własny fence kolejki. Oczekiwany digest 2 MiB pochodzi z audytu rzeczywistej
tekstury gry. Jest dodatkową kontrolą zawartości obserwowanego uploadu,
a odczyt danych nie opiera się na kopii assetu z archiwum. Wymagamy także
zgodności żywego holdera z flagą bypass 0x40, rejestru SRV, jego rewizji,
mappingu komponentów i niezmienności zasobu po uploadzie. Obserwacja
tekstury odbywa się bez bariery na jej oryginalnym zasobie. Zasoby mirror
pozostają ważne do potwierdzonego końca ich GPU i cyklu życia listy.
Rejestr porównuje canonical IUnknown przy aliasach interfejsów COM.
W razie niepotwierdzonego submission zachowuje ograniczone piny, a
późne zakładanie hooka nad innym detourem REDGraph jest odrzucane.
Pula czterech kandydatów ma 512 MiB budżetu żywych unikatowych źródeł
uploadu, osobną własną kopię tekstury, marker i CPU payload.
Niepotwierdzony upload ma szczegółowy powód w JSON, z zachowaniem reason
oryginalnego natywnego trackera. Legacy diagnostyka zachowuje stałe bez
payloadu z nowego toru.

Pusty wynik ID jest dostępny przez osobny certyfikat rzeczywistego
bufora bez dodatnich fragmentów, po clear/seal, sprawdzeniu obu markerów,
fence, doboru D32 i grafu. Status odczytu nie jest deklaracją pokrycia.
Kolektor dodatkowo wymaga stabilnego rejestru, owner callback tej klatki,
braku pozytywnych lub niejednoznacznych pikseli niezależnego replay, braku
pominiętych znanych NPC i potwierdzonej obserwacji grafu transparent.
Nieznany pominięty draw przy zarejestrowanych kandydatach uniemożliwia
przyjęcie pustego wyniku. Nieznane piksele pozostają jawne.

Odbiór runtime nadal wymaga przechwyceń Cyberpunk 2077 2.5. Szczegóły
testów i zakres sprawdzeń zawiera review 0.36.31 (`reports/review-0.36.31.md`).

### 0.36.32 / cvdc.71 — pełna kwalifikacja katalogu i rozdzielenie ID od replay

Oba przypięte cache 2.5 ponownie sprawdzono programem DXC. Katalog obejmuje
3350 unikalnych PS i wszystkie 13 017 par VS/PS odczytanych z CompiledTechnique.
Przy użyciu dokładnej inspekcji, generowania dodatkowego wyjścia ID i
walidatora DXIL hosta sprawdzono każdą parę, w tym 5521 par rodzin GBuffer
i Hair_Opaque. Przejściowa kopia bytecode służyła wyłącznie lokalnym testom.

Z 4707 par mieszczących się w kontrakcie liczby celów 3/4 RT, 4669
przeszło składanie i walidację, wobec 4452 w cvdc.70. Przyjęto 217 nowych
wariantów, bez straty wcześniej walidowanych. Wszystkie 272 pary solid hair
mają teraz dowód dokładnej głębi. Pozostałe 38 par odrzuca inspekcja: 14
wiązań UAV, 16 par pojazdów z dwiema operacjami wave i 8 par billboardów
roślinności z wyjściem SV_Depth. Pary poza uzgodnionym zakresem przebiegów
mają jawny status w katalogu. Z 4669 par 4427 jest statycznymi kandydatami
replay, 140 nie ma dowodu niezależności pokrycia od wave, a 102 nie spełnia
kontraktu wejść replay. Wszystkie wymagają rzeczywistego PSO i drawu.

`native_id_shader` rozdziela inspekcję programu od warunków potoku i
prywatnego replay. Hair_Opaque wymagają pełnych wyjść materiałowych i
pojedynczego dokładnego zapisu raster Z dominującego jedyny powrót.
Kontrola CFG zachowuje wszystkie oryginalne warunki i odrzucenia. Dla
pojedynczego WaveActiveBitOr sprawdzamy, czy odrzucenia mogą wystąpić po
wave oraz czy wynik wave może wpływać na sterowanie i pokrycie. Poprzedni
kontrakt overlay 4RT zachowuje osobną zgodność z testami sprzętowymi.
Właściwości niepotwierdzone w split replay nadal mogą być badane przez
oryginalny draw z dodatkowym wyjściem ID przy dokładnym stanie PSO.
Nie rozszerzono reguł kompozycji materiałów przezroczystych.

W fallbacku historycznej kwalifikacji rzeczywisty PSO zgodny z klasą
replay może otrzymać nową inspekcję asynchroniczną po starej odmowie
stanu. Pozostałe historyczne przyczyny odmowy zachowują znaczenie.
Zachowano wszystkie sprawdzenia grafu, instancji, descriptor bindings,
stencil, rozdzielczości i końcowej głębi w obu domenach.

Mask API16 i JSON65 zachowują strukturę. Pole shader_feature_bits
przygotowania PSO rozszerza się o bity 128, 256, 512 odpowiednio dla
niezależności pokrycia wave, zgodności overlay i dokładnej głębi włosów.
Host i kolektor współdzielą znaną maskę bitów. Wyniki testów i pełny katalog
opisano w review 0.36.32 (`reports/review-0.36.32.md`).

### 0.36.33 / cvdc.72 — dowód powierzchni DepthPrepass i rejestr NPC

W sesji 0.36.32 przechwycono 67 klatek. Trzy największe ubytki ID miały
odpowiednio 4265, 3836 i 2748 pikseli natywnych. W ich rzeczywistych
DepthPrepass zaobserwowano rate 1×1 i combinery PASSTHROUGH/OVERRIDE,
czyli stopę z zaobserwowanego obrazu VRS. W odpowiadających przebiegach
ditheringu GBuffer użyto zwykle 1×1 oraz PASSTHROUGH/PASSTHROUGH. Piksele
z ubytkiem miały dodatnią głębię sceny i surowy sentinel clear w ID.
Dotychczasowy dowód materiałowy poprawnie pozostał pusty w tych miejscach.

Nowa ścieżka diagnostyczna przygotowuje wariant wyłącznie dla oryginalnego
DepthPrepass z niepustym i zakwalifikowanym PS discard. Rozszerzenie DXIL
obsługuje null output signature bez modyfikacji oryginalnych instrukcji.
Wariant dodaje per-instance etykietę oraz cel R32G32_UINT zawierający
etykietę i surowe raster Z. Oryginalny PSO zachowuje działanie D32 i S8.
Odmowy obejmują m.in. forced early depth, UAV, wave, sample frequency,
wyjście SV_Depth i brak discard. Przed draw wymagamy rzeczywistego
wiązanego DSV, jego stanu, rewizji, odnotowanych ustawień VRS, grafu
i jednoznacznego wrappera. Własny DSV snapshot ma osobną pulę, a
oryginalny OM, PSO i slot IA są przywracane po rzeczywistym draw.

Odrębne bufory GPU, markery i funkcja readbacku zachowują statusy braków,
skipped draws, nieznanych właścicieli, identyczność D32 i fence. Konflikt
grafu jest trwały w obrębie próby. Opcjonalne źródła shaderów mają własne
16 MiB budżetu, przygotowanie wariantów odrębną kolejkę 16 pozycji i cache
128 PSO. Dotychczasowy worker obsługuje najpierw główne zadania. Główna
pula źródeł shaderów pozostaje 48 MiB.

W prywatnym replay kwalifikowany DepthPrepass zachowuje oryginalną stopę.
Osobny opcjonalny bufor 4 B na wpis sparse zapisuje najbliższe bity
głębi tego przebiegu dla danego NPC. Podstawowa pula 128 MiB i pole
niezależnego materiałowego dowodu są zachowane. Resolve potwierdza
wyłącznie unikalne, dokładnie zgodne z dodatnią D32 i klasyczną etykietą
replay piksele. Tag z oryginalnego DepthPrepass jest oddzielnym dowodem.
Surowe raster Z może być inne niż D32 przy coarse rasteryzacji, co
ujawnia licznik różnych bitów. Wspólne dowody nie zastępują danych
GBuffer. Zapis obrazów jest opcjonalny i nie zmienia etykiet ID w tym
wydaniu.

Kolektor zachowuje warunek kompletnego, stabilnego rejestru dla pustej
maski ID. Po niestabilności może ponowić próbę, gdy raw observation,
niezależna maska i owner callback są prawidłowe. Obowiązuje wspólny limit
dwóch ponowień, termin wyboru klatki, anulowanie, retire i ponowna pełna
weryfikacja. Rekordy rejestru z obu końców okna są dostępne w JSON i logu.

Append-only mask API17 udostępnia `renderer_id_depth_owner_observation`
i `mask_depth_owner_replay`. JSON66 dodaje ich statusy, liczniki i opcjonalne
obrazy z oryginalnego oraz prywatnego przebiegu. Pakowanie i atomowe
sprzątanie obejmują oba pliki. Szczegóły A/B i review opisano w
review 0.36.33 (`reports/review-0.36.33.md`).

### 0.36.34 / cvdc.73 — uzupełnianie maski ID potwierdzonym właścicielem DepthPrepass

Użytkownik uzgodnił rozszerzenie maski ID o potwierdzone piksele
powierzchni NPC. Kolektor uruchamia dowód DepthPrepass podczas końcowego
przechwycenia, gdy wybrano natywne lub post ID, niezależnie od Mask and
draw-owner details. Dane potrzebne do obliczeń są przetwarzane także
bez zapisu opcjonalnych plików DDS.

Uzupełnienie następuje podczas rozwiązywania natywnego ID. Wymaga
poprawnego głównego ID z potwierdzoną tożsamością D32, surowego
sentinel zero/clear, dodatniej etykiety oryginalnego DepthPrepass,
tej samej jednoznacznej etykiety klasycznego replay i odpowiadającego
jej dokładnego prywatnego dowodu dodatniej D32. Głębia surowego
tagu jest kontrolowana pod kątem prawidłowej dodatniej raster Z,
zaś dokładną zgodność zapewnia niezależny dowód per-pixel. Nie
rozluźniamy warunku bitowej równości dowodu. Pokrycie materiału z
dotychczasowego material recovery zachowuje pierwszeństwo i osobne
liczniki. Warianty bez dowodu nie mogą uzupełniać etykiet. Prawidłowo
odczytane oryginalne dodatnie, tła i nieznane tagi nie są nadpisywane.

Końcowa natywna maska jest przenoszona do rozdzielczości po DLSS
wyłącznie dotychczasową metodą nearest source, z istniejącą kontrolą
zgodności głębi. Liczniki rozróżniają uzupełnienia native, poprawnie
przeniesione i odrzucone punkty po DLSS, także per NPC. Dowód
pokrycia materiałem nadal ma niezależny wynik w metadanych. Nie
powstaje zastępcza maska ID dla nieudanego oryginalnego przechwycenia.

Prewarm bit 4 uruchamia osobno asynchroniczne przygotowanie wariantów
DepthPrepass przy rzeczywistej obserwacji view 0, gdy wybrano ID.
Maksymalnie dwa żądania na klatkę i cztery oczekujące spekulacyjne
zadania, w istniejącej odrębnej kolejce 16 oraz cache 128 PSO. Żądania
aktywnego przechwycenia mają pierwszeństwo przed spekulacyjnymi,
a dotychczasowe główne ID/replay przed kolejką DepthPrepass. Aktywacja
prewarm nie wykonuje drawów ani nie zmienia VRS gry.

Mask API18 rozszerza maskę prewarm o bit 4. Układ poprzednich struktur
API pozostaje dostępny. JSON67 opisuje uzupełnienia, niezwrócone dowody
i pozostałe ubytki. Weryfikacja poza grą opisuje review 0.36.34 (`reports/review-0.36.34.md`).

### 0.36.35 / cvdc.74 — dowód i kompozycja przebiegów transparent

Rozszerzenie mask API19 dodaje append-only `transparent_mask_native_color`
i `transparent_mask_read` oraz osobny bit przechwycenia. Nowy moduł
`transparent_mask.cpp` wykonuje pełnoobrazowe kopie rzeczywistego RTV0
przed i po oryginalnym drawie oraz prywatny odczyt głębi fragmentu i
modyfikowanego D32. Głębia źródłowa pozostaje w obserwowanym stanie odczytu.
Rozróżniamy trzy strukturalnie zweryfikowane klasy blend. Oryginalny PS
pozostaje bez zmian, także dla dual-source, który nie otrzymuje dodatkowego
RTV. Wyłącznie geometryczny replay zero-RT ma własny D32S8 i zapis głębi.

Usunięto niejednoznaczność przeciążenia `stateRead` dla literalnego offsetu
zero i `uintptr_t`. Native OM wymaga nadal audytowanego callsite, unwind,
aktywnego holdera i dokładnego dopasowania deskryptorów; pusty RTV1
identyfikujemy przez rzeczywistą ścieżkę ustawiania render targetów gry 2.5.
Kopie wszystkich trzech RTV i DSV wykonane w chwili bindu przywracają
dokładną zawartość deskryptorów po prywatnym draw. Hooki zachowują oryginalne
argumenty wywołań COM. Nowy rejestr potencjalnych zapisów wykorzystuje
oddzielny pełny łańcuch typu 1 grafu, łączy oryginalne wywołanie indexed z
rzeczywistym batch i komponentem oraz sprawdza fence następnej klatki.
Niepotwierdzony późniejszy zapis pozostawia brak dowodu, a scissor
udowodnionego zapisu RTV wyznacza wyłącznie obszar potencjalnej eliminacji.

JSON68 rozdziela oryginalną zgodność replay/ID, dowód kompozycji i wyniki
końcowe. W obu domenach etykietę przypisujemy tylko potwierdzonemu
właścicielowi przy ścisłym sprawdzeniu głębi i RGB. Konflikty pozostawiają
nieustalone etykiety, natomiast postoje bez dowodu nie powodują
uzupełniania masek na podstawie przybliżonej geometrii. Szczegóły GPU,
budżetu, przeglądu i granic walidacji podano w review 0.36.35 (`reports/review-0.36.35.md`).

### 0.36.36 / cvdc.75 — dokładne stany transparent i RTV2

W raporcie nagrania 0.36.35 potwierdzono 1371 odrzuconych prób,
1254 poprawnie zidentyfikowane zasoby D32 i RTV0 oraz 728 prób bez
lokalnego stanu D32. W 453 z tych 728 istniał późniejszy dowód stanu
D32 z natywnego trackera. Dodatkowo część lokalnie poprawnych D32
miała niedostępny stan RTV0. Statyczna inspekcja 48 rzeczywistych
kombinacji VS/PS i blendowania ujawniła sześć odmów materiałów z
jednoczesnym zapisem Target0 i Target2 (123 drawy). Dwa drawy pozostałej
kombinacji zapisywały tylko RTV2, z zerową maską zapisu RTV0.

W `render_flow` dodano oddzielną ograniczoną pulę certyfikatów
transparent, z istniejącą kontrolą budżetu dowodów CPU. Odczyt trackera
jedynego subresource dla natywnej głębi i koloru wymaga stabilnych
wpisów mapy, potwierdzonego holdera i identycznej generacji listy. Ścisłe
RTV0=RENDER_TARGET oraz D32=DEPTH_READ|NPSR (z opcjonalnym PSR) są
sprawdzane przed i po oryginalnym drawie. Dotychczasowy lokalny stan
COM zachowuje pierwszeństwo. Tylko rzeczywisty brak wpisu dopuszcza
odczyt trackera. Pełny dowód rozwiązania pierwszego stanu i kolejności
submission jest obowiązkowy przed readback. Weryfikacja recording
odbywa się przed ExecuteCommandLists i zamraża istniejące krawędzie,
aby legalny późniejszy Reset nie unieważnił dowodu już wykonanego drawu.
Utrata jednoznaczności mapy, alias, split barrier, zmiana generacji lub
niepotwierdzony późniejszy slot pozostawiają jawny brak dowodu.

`native_id_shader` rozpoznaje non-dual-source z maską wyjść 1 albo 5.
Zachowuje oryginalny kod, rzeczywistą konfigurację RTV0/RTV2 i prywatny
zero-RT z oryginalnym discard. Ponowna statyczna inspekcja dała 47/48
struktur zgodnych (1369/1371 obserwowanych drawów). Ostatni potok
nie ma wkładu RGB. W ledgerze nie blokuje RTV0, jeżeli rzeczywista
maska zapisu tego celu wynosi zero. Możliwe zapisy UAV pozostają pod
kontrolą. Odczyt końcowy sprawdza dowód stanów także dla późniejszych
slotów, które mogłyby wykluczyć poprzedni zapis. Potencjalny zapis bez
dowodu nadal blokuje odpowiedni obszar.

Usunięto zależność dołączenia dowodu właściciela od opcjonalnej diagnostyki.
Mask API20 jest append-only i dostarcza oddzielne zestawienie przyczyn,
do 2048 szczegółowych wierszy prób, certyfikaty stanów i statusy slotów
z rangą późniejszego zapisu. JSON69 zachowuje poprzednie pola i liczy
odmowy budżetu tylko raz. Przy włączonym Mask and draw-owner details
zapis `npc_transparent_composition.dds` utrwala kandydata, potwierdzonego
uczestnika i dwie etykiety opaque dla pikseli z kompozycją. To pozwala
odtworzyć zmianę etykiet native i sprawdzić jej transfer po DLSS. Nie
utrwala pełnych surowych buforów RGB i D32 wszystkich slotów. Obraz
podlega istniejącemu budżetowi 512 MiB kolektora, limitowi miejsca,
opcjonalnej rezygnacji przy audycie głębi oraz bezpiecznemu sprzątaniu.

Testy GPU i zakres dorobku walidacyjnego opisuje
review 0.36.36 (`reports/review-0.36.36.md`). Rzeczywista dostępność
certyfikatów i pokrycie materiałów transparent w grafie gry wymagają
nowego nagrania.

### 0.36.37 / cvdc.76 — zakres OM i kopia rzeczywistego tagu depth

Audyt 144 przechwyceń 0.36.36 wykazał 532 odmowy `frozen_om` i jedną
`targets`. `freezeTransparentTargets` wymagał przynależności do mapy
`g_transparentNodes`, w której znajdowały się wyłącznie `RenderElements`.
Audytowany bind gry 2.5 odbywa się w `SetRenderTargetsMain`, odmiennym
węźle. Z zapisanych grafów zidentyfikowano 144 grupy `Transparents`,
432 węzły rysowania oraz dwa jednoznaczne zakresy OM na grupę.
Nowa identyfikacja settera pochodzi z pełnego zakresu zakończonego
unikalnym `EndRenderTargetsMain`. Nie włączamy settera do listy drawów.
Mapowanie przyjmuje wyłącznie ciągłe unikalne `RenderElements` tej
samej grupy/rangi, z poprawną kolejnością memberów i przed native copy.
Draw i jego powtórna kontrola wymagają tego konkretnego settera,
zamrożonego OM oraz istniejącego certyfikatu żywego RTUse w tej samej
klatce/list/generacji. Rebind i Reset usuwają poprzedni snapshot.
W A/B na rzeczywistych shaderach utrwalono trzy RTV i read-only DSV,
ponownie użyto pierwotnych uchwytów CPU oraz wykonano następny draw
po odtworzeniu OM. Wyniki porównano bitowo na RTV0/RTV2/D32 i w
dodatkowej kopii koloru po przywróceniu wiązania.

Drugie rozpoznanie dotyczy 144 odmów rzeczywistego wejścia DLSS
`native_state_map_unavailable`. Wrapper gry 2.5 `2E8175C` wywołuje
publiczny SetTag przy `2E818D9` (return `2E818DF`), a dopiero później
`TransitionTexture` przy `2E818F0`. Weryfikowany `sl.common.dll` 2.14.1
(SHA256 w manifeście) ma na ścieżce volatile clone sloty vtable
`transitionResources` 54 i `copyResource` 55. Przy `377D0` wywołuje
kopię clone, D3D12 backend `81310` przekazuje dokładne zasoby do
`CopyResource` (slot 17, return `8133D`). Ścieżka przejścia stanów
`681D0` -> `81170` emituje rzeczywiste `ResourceBarrier` przy `812A1`.

`copy_streamline_depth` zachowuje oryginalną ścieżkę compute. Przy
niedostępnym stanie źródła dla audytowanego jednego tagu `OnlyValidNow`
uzbrajamy pasywny zakres TLS do końca oryginalnego SetTag. Kopia jest
realizowana wyłącznie przy rzeczywistym SDK CopyResource, z tym samym
flow `debf0c27`, pełnym extenty/subresource, źródłem, listą, generacją,
potwierdzonym lokalnym stanem `COPY_SOURCE` i bez nieznanej historii.
Prywatny readback poprzedza oryginalną kopię SDK. Nie wykonuje żadnej
bariery ani zmiany root/PSO/OM na źródle. Nakładający się/nested Tag,
duplikat kopii, zmiana scope, alias, nieznane bariery i brak readbacku
pozostawiają jawny brak certyfikatu. Akceptacja tagu oraz Evaluate
wymagają także tej samej generacji. Marker zawiera frame, kind oraz
recording generation; zasoby pozostają w istniejącym budżecie i retire.
Camera API12 / JSON70 zapisują pierwszą przyczynę, wynik i licznik prób
kopii, a `snapshot_timing=3` odróżnia kopię przy rzeczywistym SDK copy.
Zachowano niezależny dowód producenta oraz porównanie jego wyniku z
rzeczywistym tagiem co do każdego bitu. Szczegóły w
review 0.36.37 (`reports/review-0.36.37.md`).
