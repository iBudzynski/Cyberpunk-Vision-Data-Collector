# Zasady pracy agentów

## Cel i bieżący zakres

Repozytorium służy do przygotowania projektu badawczego pozyskiwania i walidacji
danych wizyjnych z Cyberpunk 2077. Zawiera dwa odrębne projekty: mod do gry
oraz aplikację Python do przetwarzania danych offline.

Obecnie pracujemy nad modem dla Cyberpunk 2077 2.5 podczas zwykłej rozgrywki.
Aplikacja Python jest odłożona na później. Nie zajmujemy się Photo Mode.
Najpierw uzgadniamy zasady i specyfikację wykonawczą, a dopiero potem implementację.

REDGraph jest teraz wersjonowaną zależnością źródłową w
`mod/third_party/REDGraph/`, budowaną i dystrybuowaną razem z kolektorem.
Użytkownik dopuścił modyfikację hosta na potrzeby masek NPC. Zastępuje to
wcześniejszy wymóg korzystania wyłącznie z oficjalnego, niemodyfikowanego DLL.
Baza: REDGraph 0.6.0, commit `29b7799e434101d5d6341eec4a609093bdd76e2a`.
Manifest `UPSTREAM.json` określa bazę, rewizję CVDC, ABI identyfikacji buildu
wersję API właścicieli instancji oraz wersję API masek. API masek 6 oznacza
jeden bufor roboczy D32S8 oraz pulę 128 MiB wpisów piksel/NPC zamiast warstw
pełnego obrazu na każdego kandydata. Dopuszczone przebiegi włosów zachowują
stencil skopiowany przy draw. Oryginalne
VS/PS rysują bez celów koloru. Zachowujemy maskę natywną i po upscalingu.

- Nie aktualizuj źródeł REDGraph ani SDK do najnowszej wersji automatycznie.
  Zmiana bazy wymaga osobnego uzgodnienia, przeglądu lokalnych zmian i próby w grze.
- Utrzymuj jedną kopię źródeł REDGraph, bez drugiego checkoutu w build/_deps,
  równoległego zestawu patchy lub ukrytego pobierania hosta podczas konfiguracji.
- Zmiany integracji opisuj w `docs/redgraph-integration.md`. Przy wydaniu zmian
  hosta zwiększ rewizję CVDC i dostosuj wymagania kolektora; przy zmianie kontraktu
  rozszerzenia aktualizuj jego ABI. Zachowaj licencję i pochodzenie upstream.
- Nie refaktoryzuj całego kodu vendor do naszego stylu przy okazji integracji.
  Zmiany upstream ograniczaj do uzgodnionego zakresu.
- Nowe punkty integracji zweryfikowane dla gry 2.5 zapisuj w engine_250.hpp.
  Nie przemianowuj historycznego engine_231.hpp ani nie zakładaj zgodności adresów.
- Zachowuj zgodność istniejącego API hosta dla innych modów. Nowe mechanizmy
  masek wymagają wcześniejszego uzgodnienia; samo dołączenie źródeł ich nie wdraża.
- Release buduje i pakuje oba DLL jednym grafem CMake. Nie dołączaj do ZIP-a
  konfiguracji użytkownika REDGraph.ini, logów, PDB, przykładów ani self-test DLL.
- Maska jest osobnym przebiegiem z oryginalną geometrią/animacją, VS/PS i własnym DSV.
  Przywracaj PSO i cele gry po replay. Nie stosuj bounds jako maski ani samego
  BlendEnable jako dowodu nieprzezroczystości. Nowe shadery wymagają weryfikacji.
  Zachowuj oryginalne discard i SV_Depth, nie zastępuj PS stałą etykietą.
  Shadery zapisujące do UAV/feedback, niezweryfikowane oraz wymuszające wczesną
  głębię pomijamy z przyczyną. Blending pozostaje poza maską do uzgodnienia
  reguły pokrycia. Sam brak celów koloru nie blokuje efektów ubocznych UAV.
  Zachowaj kontrolę klatki, widoku, viewportu, rozdzielczości i markerów GPU.
  Nie oznaczaj próby jako pełnego pokrycia ani zweryfikowanego ground truth.
- Stencil EQUAL dopuszczamy tylko dla zweryfikowanych nieblendowanych PS włosów.
  Kopiuj oryginalną płaszczyznę stencil do prywatnego D32S8 przy draw; zachowuj
  oryginalne StencilRef/read mask i blokuj zapis stencil. Nie zastępuj testu EQUAL
  przez ALWAYS. Nie zgaduj zasobu z uchwytu DSV ani jego stanu: wymagaj obserwacji
  deskryptora i bariery na tej samej nagrywanej liście; brak danych oznacza jawne
  pominięcie. Przywracaj dokładny stan źródła, także połączone flagi odczytu.
- Pozycje hooków COM sprawdzaj z układem vtable w używanym Windows SDK.
  W ID3D12Device CreateSampler (slot 22) rozdziela CreateDepthStencilView (21)
  i CopyDescriptors (23), a CopyDescriptorsSimple ma slot 24. Weryfikuj również
  rzeczywiste zakładanie i odpinanie hooków oraz przekazywanie wywołań; próba
  samej funkcji kopiującej dane nie potwierdza poprawności podłączenia hooków.
- Sparse mask zachowuje najbliższą głębię każdego NPC w danym pikselu, także
  między różnymi materiałami. Nie zastępuj tego jedną najbliższą osobą dla całego
  piksela. Dopiero końcowy resolve porównuje wpisy z natywną głębią tej klatki.
  Jeden wątek obsługuje piksel w dispatchu; bariery UAV porządkują wszystkie
  draw/merge. Pula 128 MiB ma jawny status przepełnienia. Każde przepełnienie
  lub błąd listy odrzuca cały capture przed publikacją plików.
- Po merge przywracaj PSO, OM, oryginalne descriptor heaps i wszystkie znane
  graphics root descriptor tables. Compute root nie zastępuje graphics root.
  Reset/ClearState, zmiana root signature/heaps i ExecuteBundle unieważniają
  odpowiednią wiedzę; nie zgaduj nieznanych wiązań. CPU deskryptory ClearUAV
  muszą pochodzić z osobnej, niewidocznej dla shaderów sterty.
- Synchronizację maski wyznacza zweryfikowany łańcuch submission grafu (krawędzie
  typu 1), nie kolejność callbacków CPU. Typ 0 opisuje zadania CPU; nie łącz obu
  typów w jeden DAG. Dopuść tylko jednoznaczne instancje node między clear a copy.
  Zasoby muszą istnieć przed nagrywaniem grafu; snapshot po upscalingu nie może
  odrzucać prawidłowych drawów tylko dlatego, że CPU nagrał je później.
- Zachowuj natywną maskę przy odwzorowaniu do rozdzielczości po DLSS. Etykiet
  nie interpolujemy. Każdy przenoszony dodatni piksel sprawdzamy z zapisaną
  głębią po upscalingu, a niezgodności ujawniamy w metadanych. Nie przedstawiaj
  odwzorowania jako dokładnej segmentacji temporalnej rekonstrukcji DLSS.
- Nie wybieramy pojedynczej osoby według środka kadru. Maskujemy wszystkich
  kandydatów frustum, zachowując niepewnych, i wyznaczamy widoczne ID z pikseli
  końcowej maski. 0=tło, 1..N=etykiety powiązane z sesyjnymi NPC ID w JSON.
  Piksel pasujący do kilku warstw ma niepewnego właściciela — nie przydzielaj go
  arbitralnie. Brak pikseli przy częściowym pokryciu nie dowodzi zasłonięcia.
- Compute resolve zmienia root signature/PSO/heaps. Callback musi zwrócić
  RG_PASS_TOUCHED_STATE również przy błędzie po rozpoczęciu resolve. Shader-visible
  heaps i zasoby zwalniamy przez retire, także przy anulowaniu i timeout.
  Ograniczenie pamięci odrzuca przechwycenie, nie skraca po cichu listy NPC.
- Kolektor sprawdza tożsamość hosta przy uruchomieniu. Nie omijaj kontroli
  wersji ani nie oznaczaj niezaimplementowanych możliwości jako dostępnych.

## Poprawność przechwycenia a kwalifikacja datasetu

- Mod odpowiada za techniczną poprawność przechwycenia: wymagane obrazy,
  odczyt GPU, limity buforów, kontrolę klatki/widoku i atomowy zapis plików.
  Krytyczny błąd przechwycenia lub zapisu odrzuca całą próbę. Zachowaj istniejące
  kontrole, budżety i tolerancje; podział odpowiedzialności ich nie osłabia.
- Technicznie poprawne przechwycenie jest materiałem źródłowym, nie automatycznie
  zaakceptowaną próbką datasetu. Mod zapisuje dostępne anotacje, statusy braków,
  niepewności i przyczyny odrzucenia ich dowodów. Brak/nieweryfikowana anotacja
  pozostaje jawna (status/null); nie zgaduj danych i nie oznaczaj jej jako poprawnej.
- Aplikacja Python odpowiada za kwalifikację materiału do datasetu według
  uzgodnionych kryteriów kompletności i zgodności. Może ponownie oceniać istniejące
  przechwycenia bez przebudowy moda i powtarzania sesji w grze. Odrzucenie oznacza
  wykluczenie z eksportu datasetu z podaniem przyczyny; oryginały zachowujemy do
  diagnostyki i ponownej oceny. Usuwanie źródeł wymaga odrębnego uzgodnienia.
- Klatka z widoczną postacią/ciałem bez wymaganych poprawnych oznaczeń nie
  kwalifikuje się do docelowego datasetu. Dotyczy to także przygotowanych ciał
  i dekoracji niebędących zwykłym NPC. Mod może zapisać taką klatkę jako materiał
  źródłowy; jej wykluczenie należy do kwalifikacji offline. Nie rozszerzamy teraz
  moda o rozpoznawanie tych obiektów ani o ich maski/rigi.
  Wyjątki 0.36.29 i 0.36.30 uzgodnione z użytkownikiem dotyczą audytowanych
  żywych postaci systemu animowanego tłumu q303 i inst_club oraz przygotowanych
  ciał z potwierdzonych komponentów katalogu 27 szablonów corpse. Odrzucamy
  cały zrzut z wybranymi danymi NPC, jeżeli oryginalny draw powiązany z
  potwierdzonym komponentem tłumu lub przygotowanego ciała zapisze piksel o bitowo tej samej,
  dodatniej głębi w D32 sceny. Brak dowodu jest jawny, a pozostałe ciała
  i dekoracje nadal podlegają kwalifikacji offline.
- W pracach nad aplikacją offline uwzględnij niezależną segmentację z RGB
  i porównanie z maską moda. Wyraźny brak etykiety lub istotny ubytek maski
  wyklucza próbkę z eksportu, a niejednoznaczność kieruje do ręcznej oceny.
  Model i progi ustalamy po walidacji na ręcznie sprawdzonych klatkach.
  Przypisanie przyczyny do shadera wymaga danych o drawach. Nie deklaruj
  wykrywania wszystkich braków ani ground truth.
- Ten podział zastępuje wcześniejszą regułę odrzucania takich klatek przez mod
  przed zapisem. Aplikacja Python i jej filtry nie są jeszcze implementowane;
  folder processor/ powstanie dopiero przy rozpoczęciu uzgodnionych prac.

## Statyczne rigi — bieżący etap

- Odczyt rigów jest po stronie game_collector na wątku gry, dopiero po odczycie
  końcowej maski po DLSS i tylko dla NPC z postPixels>0. Nie odczytuj rigów
  wszystkich kandydatów frustum. Writer otrzymuje wyłącznie własne kopie danych, bez wskaźników
  ani uchwytów silnika. Nie wymuszaj ładowania zasobów przez Load/Fetch.
- Łącz widocznego NPC przez istniejące npc_id i mask_label, a rig przez
  rzeczywistą referencję komponentu animowanego. Nie zgaduj rigu z nazwy root,
  odzieży czy podobieństwa kości. Nieobsługiwane skin bindings oznaczaj jawnie.
- Worker przekazuje do Running update tylko widoczne ID. Zachowuj oryginalne
  uchwyty NPC aż do odczytu/anulowania; wynik musi należeć do tego samego frame.
  Nie czekaj na workerze bez limitu. Brak aktualizacji wątku gry oznacza jawne
  braki rigów przy zachowaniu poprawnie odczytanych obrazów, bez blokowania F8.
- Definicja jest wspólna w obrębie przechwycenia; rig_id jest lokalny dla niego.
  Zachowuj pełne dostępne nazwy, rodziców i transformacje referencyjne, bez COCO-17.
  Brak danych ma status i null. Nie przedstawiaj reference pose jako bieżącej pozy
  ani nie deklaruj zgodności wiązań komponentów z renderowaną klatką.
- Pliki rigs/rig_<numer>.json są częścią atomowego zapisu. Uwzględnij je w
  limicie miejsca i kontrolowanym sprzątaniu nieudanej próby; nie usuwaj obcych
  plików ani ukończonych przechwyceń. Schemat capture.json od wersji 0.16.0: 18.

## Obserwacja dynamicznych póz root — 0.16.0

- F8 wykonuje niezapisywaną próbę widoczności, rejestruje tylko jednoznaczne
  komponenty `root` widocznych ID, a następnie przechwytuje właściwą klatkę.
  Nowo widocznych osób nie usuwaj z maski; jawnie zapisuj brak ich próbki pozy.
- Odczyt jest pasywny, po oryginalnym `animAnimNode_Output::Sample` i tylko
  dla zarejestrowanych komponentów. Nie zmieniaj grafu, pozy ani root motion.
  Kontekst jest współdzielony/pulowany: rozpoznawaj komponent przy każdym wywołaniu.
- Metodę wybiera RTTI oraz kontrola PE/prologu, nie samo wyszukiwanie sygnatury.
  Układ animacji w `engine_250.hpp` jest oznaczony jako kandydat do walidacji
  w grze. Nie przedstawiaj go jako potwierdzonego przez samą kompilację.
- Kopiuj ukończoną próbkę przed nagraniem pierwszej pary RGB/depth. Zachowuj
  sample_id, QPC i obserwacje licznika silnika; żadne z nich nie dowodzi zużycia
  pozy przez renderer. Nie przypisuj późniejszej próbki wstecz do obrazu.
- Łączenie z końcowym rig_id wymaga tego samego przypiętego komponentu i zasobu
  rigu. Nazwa root służy wyborowi komponentu, nie zgadywaniu definicji rigu.
  Zachowuj pełny zadeklarowany stos pozy, także dodatkowe transformacje.
  Mapowanie rigu wymaga unikalnych hashy nazw, zgodności rodziców i powtórnej
  kontroli końcowego rigu. Nie zakładaj mapowania i→i ani nie obcinaj bufora.
- Dopuszczamy częściowy szkielet, jeśli każda zadeklarowana kość próbki ma
  jednoznaczną nazwę i zgodnego rodzica. Mapowanie ma domenę pełnego rigu:
  brak kości = UINT32_MAX wewnętrznie, null i unavailable_in_sample w JSON.
  Nie odtwarzaj braków przez reference pose, IK, interpolację lub zgadywanie.
  Nie łącz dziecka przez brakującego rodzica i nie promuj pomocniczych wpisów
  stosu do kości ciała. Nakładka rysuje tylko potwierdzone łańcuchy.
- Przy tej samej próbce kopiuj deklarowane liczniki, nazwy, rodziców i dostępne
  reference LS metadanych stosu. Kontroluj sumy liczników, limity kopii, stabilność
  nagłówków/tablic i hierarchię. Brak metadanych blokuje mapowanie/nakładkę,
  ale nie usuwa poprawnie skopiowanego pełnego stosu z zapisu diagnostycznego.
- Nazwy CName rozwiązuj na wątku gry po skopiowaniu hashy. Callback Sample
  i writer nie mogą wywoływać ToString na obiektach silnika. Nie eksportuj
  adresów wskaźników ani dowolnych zrzutów pamięci. Funkcji dodatkowych wpisów
  nie zgaduj z ich liczby; zapisuj zaobserwowane nazwy/rodziców i statusy.
- Silnikowe uchwyty zwalniaj na wątku gry. Okno obserwacji i rearm mają timeout;
  brak próbki nie blokuje poprawnych obrazów. Anulowanie kończy obserwację.
- `pose_check.dds` jest oddzielną nakładką kontrolną na kopii RGB po DLSS,
  bez zmiany źródłowych obrazów. Nie dowodzi końcowej pozy po IK/fizyce,
  kolejności kości ani dokładnej synchronizacji. Uwzględnij go w limicie dysku
  i bezpiecznym sprzątaniu atomowego zapisu.

## Obserwacja skinningu i porównanie po DLSS — 0.24.2

- Głównym odniesieniem są RGB i maska po DLSS. Natywne obrazy pozostają do
  walidacji. Nie utożsamiaj zgodności z klatką źródłową z dokładną zgodnością
  temporalnej rekonstrukcji DLSS.
- Skinning API 9 hosta cvdc.24 obserwuje UpdateSkinning i mapowanie palety.
  Od 0.36.17 obserwujemy przypięte NPC z sumy kandydatów frustum (także
  niepewnych i zasłoniętych) z uzbrojenia próby wstępnej i aktualnego
  odczytu przy rejestracji. Surowy graf root nadal dotyczy wstępnie widocznych
  ID, a statyczne rigi i eksport kości wyłącznie końcowo widocznych ID.
  Układ 2.5 w
  engine_250.hpp ma status kandydata potwierdzonego statycznie, wymagającego runtime.
- Katalog odczytu palet obejmuje 2369 statycznie zweryfikowanych HASH-chunk
  identyfikatorów VS z obu cache gry 2.5. Pochodzenie, sumy cache i katalogu
  zapisuje UPSTREAM.json/skinning_shader_audit. Jest to kwalifikacja kodu VS,
  nie runtime proof i nie whitelist masek. Katalog jest posortowany dla
  binary_search. Nie dopisuj hashy na podstawie nazwy ubrania, samej semantyki
  wejściowej ani podobieństwa shadera. Nowe warianty wymagają audytu odczytu
  raw t10 przez current base/stride i trzech wierszy float4 użytych przez SV_Position.
  Nie utożsamiaj previous base skin.z z current skin.x. Po aktualizacji cache
  trzeba ponowić audyt; nie ładuj automatycznie nieznanych VS. Nie dystrybuuj
  bytecode gry ani roboczych deasemblacji. Dotychczasowe kontrole drawu, layoutu,
  buforów, synchronizacji i pełnego dopasowania CPU/GPU nadal obowiązują.
- Runtime binding ma własną kopię inverse-bind: nie wymagaj równości adresów
  jej tablicy z CMesh. Zwykłą ścieżkę rozpoznaj po metodach źródła i konstruktora
  w engine_250.hpp. Wymagaj aktualnego bindingu komponentu, identycznej referencji
  zasobu i kontrolera weak/strong, obu znaczników ważności silnika, fingerprintu
  źródła oraz pełnej zgodności bajtów i liczby macierzy w oryginalnej kolejności.
  Fingerprint nie zastępuje tożsamości zasobu ani porównania zawartości.
- Obsługujemy rozpoznaną ścieżkę zwykłego SkinnedMesh oraz konkretny wariant
  MorphTargetSkinnedMeshComponent z engine_250.hpp. W morph źródłem jest
  załadowany MorphTargetMesh.baseMesh przez istniejący token; macierze +2f8
  zastępują bazowe zarówno w fingerprint, jak i porównaniu kopii bindingu.
  Inne konstruktory i nierozpoznane układy mają jawny binding_reason w JSON;
  nie interpretuj uchwytu MorphTargetMesh jako CMesh. Nie usuwaj kontroli pochodzenia,
  by uzyskać więcej próbek. Powtórnie kontroluj nagłówki, znaczniki i pełny
  skopiowany payload źródła; kopie robocze wliczaj do limitu 64 MiB.
- Dekoduj rzeczywiste mapowanie źródło/siatka/paleta; nie zakładaj i→i.
  Wpisy zastępowane przez silnik referencją pozostają niedostępne jako żywa poza.
- Kopia CPU palety i wejściowych pozycji skinningu jest zamrażana przy append
  instancji, przenoszona przez konkretny batch do draw i kopiowana przez klienta.
  Nie odczytuj późniejszego stanu proxy w callbacku klienta. Zatrzymaj obserwację
  przed zwolnieniem uchwytów NPC na wątku gry. Limit kopii 64 MiB nie skraca
  listy; przepełnienie odrzuca capture.
- Potwierdzenie GPU dotyczy konkretnego drawu i próbki: odczytuj przez faktycznie
  związany VS t10 oraz IA INSTANCE_SKINNING_DATA.xy, nie przez zgadywany offset
  z obiektu CPU. Dopuszczaj wyłącznie audytowane hashe VS i układ instancji 64 B.
  Marker, fence i zatwierdzony graf muszą potwierdzać wykonanie kopii przed zapisem.
  Porównuj wszystkie bajty palety i rzeczywistą transformację instancji.
  Osobno sprawdzaj, że skopiowane QS odtwarzają paletę przez model * wybrane
  inverse-bind, w konwencji kolumn CMesh i wierszy palety. Tolerancja wynika
  z błędu arytmetyki float, nie z odległości wizualnej. Nie potwierdzaj pozy
  przez samą zgodność palet CPU/GPU, jeśli skopiowane QS jej nie odtwarzają. Brak
  zasobu/stanu, nieobsługiwany shader albo różnica nie jest potwierdzeniem GPU.
  Flagi gpu_palette_consumption_verified i root_skin_source_verified mogą być
  true tylko dla pełnego zadeklarowanego zakresu eksportowanych próbek z dowodem.
  Nie rozszerzaj tego na wszystkie materiały, inne ścieżki silnika ani DLSS temporal.
- Najnowszy ukończony update CPU nie jest dowodem wersji użytej przez GPU.
  Zachowuj wersje w budżecie CPU; append zamraża niezmienny łańcuch już ukończonych
  kopii. Dopasowanie wymaga identyczności całego payloadu GPU i tego samego
  rzeczywistego komponentu, epoch, przypiętego rigu oraz źródła bindingu.
  Przejściowy adres bufora pozy nie jest tożsamością zasobu. Nigdy nie dołączaj
  późniejszych aktualizacji, nie wybieraj po QPC ani najmniejszym błędzie.
  Wiele równych palet dopuszczaj wyłącznie przy identycznych nazwanych QS
  i mapowaniu; inaczej jawny status niejednoznaczności. Writer i nakładka muszą
  otrzymać pełną kopię dopasowanej wersji, nie tylko zmienioną flagę GPU.
  Zachowuj append_sequence, resolved_sequence, liczniki kandydatów i pierwotne
  różnice. Nie zeruj błędów pierwotnej próby w metadanych. Kości checks[] eksportuj
  dopiero po wyborze źródła nakładki; null musi odpowiadać faktycznej dostępności.
- Źródło pozy identyfikuje rzeczywisty dispatch ISkinableComponent do runtime
  bindingu, z zachowaniem TLS przy zagnieżdżeniu. Rejestruj i przypinaj załadowane
  komponenty animowane i ich rigi ciała/głowy na wątku gry; sprawdzaj zasób ponownie
  przy próbkowaniu i końcowym inventory. Nie zgaduj źródła z nazw komponentów.
- Budżet dowodów CPU wynosi 64 MiB, GPU osobne 64 MiB, liczone z wyrównaniem
  alokacji committed buffers. Przepełnienie odrzuca capture. Bufory i referencje
  GPU zwalniaj przez retire, także po anulowaniu. Odczyt IA wymaga znanego zasobu
  i prawidłowego stanu: GENERIC_READ dla UPLOAD/GPU_UPLOAD lub obserwowanego NPSR.
- Dowód GPU grupuj przez frame, append_sequence i owner_generation. Odrzucony
  draw nie zamyka grupy: próbuj kolejnych drawów tej samej instancji, aż nagrasz
  poprawną kopię. Nie zmieniaj przy tym zamrożonej historii CPU ani world z append.
  Zachowuj każdą próbę i dokładny reason oraz VS hash przed kontrolą whitelisty.
  evidence_draw_id musi wskazywać faktyczny draw kopii, nie pierwszy odrzucony.
  Nagrana kopia nadal wymaga fence, markera, pełnej zgodności palety i QS.
  Nie próbuj kolejnego drawu po nagraniu poprawnej kopii, by ukryć różnicę bajtów.
  Rejestr prób wliczaj do CPU 64 MiB; przy overflow odrzucaj cały capture.
- Na pose_check.dds cyjan oznacza wyłącznie skinning potwierdzony przez GPU,
  biały kontur maski po DLSS. CPU i graf pozostają zapisane jako surowe obserwacje;
  nie rysuj z nich fallbacku i nie domieszaj do potwierdzonych kości.
  Potwierdzone próbki tego samego NPC/source_component_id/rigu muszą mieć
  zgodne pełne QS wspólnych kości oraz spełniać dotychczasową kontrolę world.
  Konflikt między potwierdzonymi próbkami wyklucza tę kość i ma jawny status
  conflicting_gpu_confirmed_samples. Nie uśredniaj ani nie zwiększaj tolerancji.
  Każdy komponent źródłowy zachowuje własny rig_id i hierarchię. Łącz ciało
  i głowę przez npc_id oraz rzeczywiste source_component_id. Nie sklejaj rigów
  przez podobne nazwy ani nie zastępuj brakujących kości reference pose.
  JSON zachowuje pełną domenę rigu, null dla braków i dostępne QS model-space.
- Hooki natywnych funkcji wymagają audytu rejestrów żywych w callerach, nie
  tylko poprawnej sygnatury C++. Kompilator gry może zachowywać rejestry volatile
  ponad ABI Windows. W 32d3bc R10 przechowuje handle przez call 32d400; zwykły
  detour C++ konstruktora powoduje crash. Hookuj cały sender 32d3bc, pozostawiając
  32d400 bez zmian. Nie hookuj wspólnego leaf Compose 32a758; używaj jego czystej
  matematyki na własnych kopiach i sprawdzaj rzeczywisty wynik dziecka/publikacji.
  Sprawdzaj prologi oraz callsites niehookowanych helperów. Nowy kod nie może
  psuć ścieżki bez aktywnego capture, także podczas uruchamiania gry.
- Odbiór world zwykłej aktualizacji kolejki: 32daa0, call 32dbc6 przez
  Mesh vtable+88 -> 29aa60 -> 32be4c. Metoda +90 i jej helper 2e78c20 to inna
  ścieżka; nie zastępuje obserwacji aktualizacji kolejki. Receiver ma trzy
  argumenty (proxy, bounds, descriptor) i zwraca bool, który przekazujemy bez
  interpretacji jako sukcesu odczytu. Sprawdzaj callsite, vtable i łańcuch zapisu,
  nie tylko fakt, że funkcja gdzieś zapisuje macierz. Poza potwierdzonym callerem
  zapisuj jawny brak obsługi (w tym syntetyczny world wieloinstancyjny).
  observation_status zachowuje powód pierwotnego odbioru. Brak odbioru nie może
  zmienić się w konflikt przez porównanie pustych ID z poprawną próbką palety.
  Kontrole source identity/append/resolve dotyczą tylko dotąd poprawnego dowodu;
  wcześniejsze odrzucenia zachowują własną przyczynę, a brakujące ID/event są null.
- Publikację world rejestruj dla obu senderów: 32d3bc (cztery argumenty)
  i 3dbbdc (sześć, w tym dwie referencje skinningu). Oba używają tych samych
  kontroli źródła i ścisłego payloadu world/scale. Druga droga nie jest
  syntetycznym world wielu instancji; normalne aktywne ciało/odzież jej używają.
  Referencje skinningu przekazuj do oryginału bez zmiany i bez przechowywania
  ich w writerze. Zachowaj natywne posiadanie zasobów przez komunikat/kolejkę.
  Zakładanie, rollback oraz odpinanie muszą obejmować ten sam zestaw hooków.
- Sender tworzy tylko prywatną próbę publikacji. Dowód przyjęcia powstaje w
  handlerze kolejki 32c058 wyłącznie dla jednoznacznego NOWEGO wpisu 128 B.
  Wynik true nie wystarcza (obejmuje też deduplikację bez wpisu). Wymagaj stałych
  nagłówków bufora/liczników i pełnej zgodności proxy/world/scale/bounds/referencji/
  flag, bez nakładających się wywołań dla tego samego proxy. Nie serializuj
  oryginalnych funkcji silnika własnym mutexem. Nie dopasowuj odbioru przez
  wyszukiwanie wszystkich równych payloadów: znany caller +88 wskazuje konkretny
  wpis kolejki przez descriptor-20h. Wpis ma kontrolowany cykl życia i znacznik
  zużycia; samo podobieństwo adresu po ponownym użyciu bufora nie jest dowodem.
  Kopię rekordu i generację world zamrażaj PRZED oryginalnym odbiorem; po nim
  odrzuć wynik przy zmianie generacji. Generacja rośnie przy każdym zerowaniu
  rejestru, również skinning_sources, niezależnie od watch_epoch palety.
  Po zerowaniu poczekaj pasywnie na naturalne wyjście wcześniejszych callbacków
  kolejki, bez blokowania wątku gry/workerów. Nakładanie odbiorów lub publikacji
  oznacza jawny brak dowodu, nigdy wybór innego lub późniejszego rekordu.
- World bindingu odczytuj z runtime ITransformAttachment, nie parentTransform
  +90 (to definicja bindingu). Native 405ab8/4056c8 wybiera przychodzące attachmenty
  w [0, incomingCount +80) z tablicy +70. Kontroluj nagłówki, RTTI, weak source
  +30/+38 i destination +40/+48. Wybieraj attachment tożsamy z faktycznym wywołaniem; duplikaty wpisu odrzucaj.
- Obserwuj całe update 93a638 i 329890. Drugi publikuje PRZED propagatorem
  32a844. Nie ograniczaj źródła do TLS rodzica propagatora. Tożsamość faktycznie
  wywołanego attachmentu i source wymaga audytowanego callsite i pasywnego
  RtlVirtualUnwind: porównuj nieulotne rejestry/lokale callera i adres bufora
  wyniku, nie tylko world. Brak unwind/kontekstu ma status; nie zgaduj RBP/RSP.
- HardAttachment (3614618, resolver 32b100) kopiuje source world. SlotAttachment
  (3030580/329a20), nieznane warianty, jawny world z 2456f8c oraz root update
  329555 bez resolvera pozostają niepotwierdzone. Równy wynik slotu nie dowodzi
  direct bindingu. Nie hookuj wspólnego resolvera ani Compose.
- JSON28 zachowuje update_path, binding_kind i dokładne statusy 14..50, zamiast
  publication_outside_verified_binding_path. Generacja i pasywne wygaszanie
  obejmują update, oba sendery, queue i receiver. Nie zapisuj wskaźników w JSON.
- Flagi runtime attachmentu +50 są obserwacją cyklu życia, nie uniwersalnym
  dowodem aktywności. Filtr bit3/bit1 z budowania cache propagacji 403fd4 nie
  unieważnia faktycznie wykonanego resolvera. Dopuszczenie wymaga znanego
  callsite, tożsamości attachment/source/child/output i wszystkich kontroli
  źródła/rig/Compose/publikacji/GPU. Zachowuj surowy bajt, oba bity i kontrolę
  niezmienności flag podczas update. Brak odczytu = null, nie flaga zero.
- Końcowy dowód world zamrażaj z append TEGO drawu, który nagrał kopię GPU;
  jego evidence_draw_id musi zgadzać się z dowodem GPU. Nie pozostawiaj world
  pierwszej odrzuconej próby i nie podmieniaj historii CPU ani world siatki.
  Rejestr prób zachowuje pierwotne statusy world/observation, flagi, path/kind
  i publikację/odbiór. Wszystko wliczaj przez sizeof do dotychczasowego budżetu.
  Po nagraniu kopii nie wybieraj innego drawu, aby ukryć błąd. Konflikty między
  potwierdzonymi certyfikatami source/local są trwałe; brak dowodu nie jest
  konfliktem i nie może zastępować certyfikatu nagranej kopii.
- JSON28 rozdziela sample_collection_incomplete, exported_samples_world_verification
  oraz skeleton_output_status. Żadne z nich nie deklaruje pełnego szkieletu ani
  wszystkich NPC/materiałów na podstawie samych dostępnych próbek.
- sample_collection_incomplete dotyczy wyłącznie zbioru ID przekazanego do
  WatchNpcSkinning po próbie widoczności. Nie odpytuj skinning_snapshot dla innych
  kandydatów frustum i nie traktuj ich oczekiwanego braku jako błędu. Zachowaj
  błędy rejestracji i brak próbek wewnątrz obserwowanego zbioru. Nowo widoczni NPC
  spoza tego zbioru nadal mają jawny brak pozy, bez usuwania ich z maski.
  Zakres zachowuj przez rearm, zeruj przy stop/anulowaniu, kopiuj do wyniku frame.
  JSON28 zapisuje sample_collection_npc_ids, watch_registration_result oraz
  skipped_out_of_scope_ranges. JSON51 zachowuje także osobne ID maski wstępnej,
  klatkę i wynik rejestracji przypiętych źródeł. Nie zastępuj zakresu późniejszą
  widocznością. Nie wymagaj aktualizacji wszystkich zasłoniętych kandydatów
  przed uzbrojeniem klatki końcowej. Zachowaj istniejące budżety CPU i GPU.
  Gdy wybrano 2D lub 3D, brak wymaganej kości u NPC widocznego w końcowej
  masce odrzuca zrzut przed zapisem, także przy nowym NPC spoza zakresu watch.
- World szkieletu pochodzi z rzeczywistego źródła animacji, oddzielnie od
  world siatki GPU. Obserwuj natywny parent binding, lokalny transform dziecka,
  wynik Compose, payload publikacji oraz rzeczywiste zużycie w setterze renderera.
  Zamrażaj dowód przy append, niezależnie od wyboru wersji palety CPU. Bez
  inverse-fit, stałego offsetu, wyboru ciała po nazwie ani późniejszego world.
  Dopuszczaj bezpośredni binding do przypiętego źródła, jednostkową skalę
  i znaną ścieżkę publikacji. Inne warianty mają jawny status i null; nie rysuj
  fallbacku z world siatki. Równe payloady dopuszczaj tylko przy identycznym
  źródle, source world i child-local; niejednoznaczność blokuje canonical world.
  Rejestr publikacji/odbiorów wliczaj do CPU 64 MiB i sprzątaj przy anulowaniu.
  Numer publikacji jest lokalnym identyfikatorem równoważnego dowodu, nie
  silnikowym ID kolejki. Sam dowód CPU nie zastępuje exact-world GPU/fence/grafu.
- Stos grafu pozostaje wyłącznie bazą porównawczą zapisaną w JSON. Punkt poza etykietą NPC nie oznacza sam
  w sobie błędu ani zasłonięcia; stawy leżą wewnątrz ciała i mogą być niewidoczne.
- Schemat capture.json: 28; identyfikacja buildu ABI 2, mask API 6 i owner API 1
  zachowane. Nie deklaruj zakończenia walidacji skinningu bez próby w grze.

## Kamera GPU i wejście DLSS — 0.26.2

- Host cvdc.30 / camera API 4 / JSON32. Nowe pola dopisujemy na końcu API,
  zachowując stary prefiks. Kolektor sprawdza wersję i dokładny build hosta.
- cb12 to obserwacja CPU. Dowód pochodzi z rzeczywiście związanego VS b1
  przy jednym audytowanym draw głównego GBuffer: rows 28..31 i integer origin
  row 38 / 131072. Katalog 1501 VS i hash są w manifeście. Nie rozszerzaj dowodu
  tego draw na wszystkie materiały, shadery ani widoki.
- Wymagaj znanych CBV tables/heaps/viewportu, grafu, markera frame/draw i fence.
  Odtwarzaj dokładny graphics root, heaps, tabele i PSO. Dwa committed buffers
  rezerwują 128 KiB; zasoby i pipeline zwalniaj przez retire. Nagrana kopia bez
  poprawnego markera/readback odrzuca capture. Brak audytowanego draw oznacza
  brak certyfikatu, bez udawania poprawności.
- Publiczne slSetConstants/slSetTag/slEvaluateFeature obserwuj pasywnie, tylko
  dla wybranej klatki. Sprawdzaj GUID/wersje, callsite, kontekst node/view,
  token, viewport, listę poleceń oraz rzeczywiste zasoby i extenty RGB/depth.
  SR=0, RR=1001; Frame Generation nie potwierdza upscalingu. Nie wywołuj metod
  FrameToken, nie eksportuj wskaźników i nie trzymaj mutexa przez oryginał.
- Stałe/tagi zamrażaj przed Evaluate, kontroluj ich wersję po powrocie. Następne
  klatki nie mogą nadpisać obserwacji podczas oczekiwania na GPU. Anulowanie
  i rearm kończą stare okno. Nie dołączaj późniejszych danych do wcześniejszej próby.
- Native zachowuje jitter i W-Z. Post RGB używa zaobserwowanej projekcji bez
  jittera dopiero po pełnej kontroli. Nie zeruj off-center, nie dopasowuj offsetu
  ani znaku do wyniku. Budżety arytmetyki float nie zmieniają tolerancji skinningu.
- Post depth i maska nadal pochodzą z odwzorowania native, a RGB jest temporalne.
  Nie deklaruj dokładnej segmentacji każdego piksela DLSS. camera_check jest
  na RGB po DLSS; ruch/odsłonięcia nie dowodzą błędu kamery. Brak certyfikatu
  to jawna niekompletność anotacji do kwalifikacji offline. Kompilacja i wygląd
  nakładki nie zastępują próby w grze.

### Powiązanie głębi DLSS — 0.26.2

- Host cvdc.30 / camera API 4 / JSON32. Kamera i przetwarzanie depth mają
  niezależne wyniki. Zgodność depth wymaga pełnej równości float32 albo pełnego
  dowodu producenta: wejście to zapisany geometry depth, oryginalny shader
  powtórzony na prywatnym DSV odtwarza wynik, a wynik jest rzeczywistym wejściem
  Evaluate. Każde porównanie obejmuje wszystkie piksele, bez epsilon i fitowania.
  Sam hash PS/VS, równy DSV lub zakres >=0.9 nie uprawnia do potwierdzenia.
- ModifyDepth musi być jednoznacznym węzłem zatwierdzonego łańcucha submission
  typu 1 między clear i copy, tak jak RenderElements. Osobny observer drawu
  nie zależy od zakresów właścicieli NPC. Dopuszcza wyłącznie audytowany fullscreen
  draw 3x1 (także RG_DRAW_SYSTEM), main view, znane VS/PS z engine_250.hpp,
  zgodny root signature i cache root silnika, pełny viewport/scissor i jawnie odczytane t0 z rzeczywiście
  związanej sterty. CBV b0/b1/b6/b12 rozpoznaj przez bieżącą definicję root silnika.
- Replay zachowuje oryginalne VS/PS i wszystkie ich wiązania; zapisuje wyłącznie
  do własnego DSV o zgodnym formacie. Wymaga depth ALWAYS/write ALL, braku
  stencil, koloru, predykacji i aktywnych/nieznanych queries. Stan predykacji
  obserwuj przez slot 55 GraphicsCommandList, scissors przez 22. Timestamp
  EndQuery nie może zamykać innego zapytania. ClearState zachowuje historię
  stanów zasobów i aktywne zapytania; Reset zaczyna nową generację nagrania.
- Historia stanów jest ciągła i należy do listy/generacji, nie wątku ani cache
  ośmiu wpisów. Przypięcie COM chroni przed ponownym użyciem adresu. Limity:
  256 list, 1024 zasoby/listę, 64 podzasoby/zasób i 131072 wpisy stanów globalnie.
  Brak/split/aliasing oznacza nieznany stan. Przepełnienie podczas przechwycenia
  odrzuca próbę; poza nim utracona historia nie może tworzyć dowodu. Nie zgaduj
  COMMON ani stanu z wrappera Streamline. Bufory pomocnicze wliczaj do 512 MiB
  budżetu GPU z wyrównaniem committed allocations; własne zasoby zwalniaj przez retire.
- ResourceLifecycle: OnlyValidNow=0 kopiujemy PRZED oryginalnym SetTag;
  UntilPresent=1 i UntilEvaluate=2 przed Evaluate. Nie dereferencjonuj później
  tagu 0. Tag 2 wygasa po Evaluate także przy błędzie. Nieznane lifecycle,
  extensions, duplikaty i ephemeral RGB nie mogą tworzyć certyfikatu. SetTag,
  frame/view/token/viewport/lista i Evaluate muszą przejść dotychczasowe kontrole.
- Kopie wejścia/wyniku/replay mają osobne markery frame/draw/kind, a GPU kopia
  CBV własny marker. GPU b12 musi zgadzać się bitowo ze składowymi kamery
  użytymi przez PS (rows 21..24.xyz, 27.zw); różnice innych słów zachowujemy
  oddzielnie. GPU b6 musi potwierdzać adresowanie tych samych pikseli, bez
  dopasowywania offsetu. Sprawdzaj wszystkie po fence, również przy niedostępnym
  innym odcinku audytu. Błąd nagranej kopii/Map/markera odrzuca capture.
  Wiele producer drawów lub Evaluate jest niejednoznaczne, nie wybieraj wyniku.
- producer_draw_id jest lokalnym ID audytu depth, nie ID drawu właścicieli NPC.
  correction_verified wymaga całego łańcucha; nie rozszerzaj wyniku na inne
  shadery, widoki, materiały ani temporalną rekonstrukcję DLSS. Nie zmieniaj
  historycznego resource_match_mask ani tolerancji skinningu/world.
- pre_dlss/dlss_input_depth.dds zachowuje rzeczywisty snapshot wejścia DLSS
  jako R32_FLOAT w wewnętrznej rozdzielczości. Jest częścią atomowego zapisu,
  budżetu dysku i jawnej listy sprzątania. Brak ma status i null w JSON.
  Dotychczasowe depth.dds pozostają surowe: broń/ręce gracza mogą mieć specjalne
  kodowanie; nie unprojektuj go jako zwykłej sceny. Dodatkowego pliku nie nazywaj
  głębią po temporalnej rekonstrukcji ani gotową mapą odległości w metrach.
- API 4 dopisuje pola rg_camera_depth i funkcje na końcu rg_host. Starszy
  camera_depth_snapshot respektuje struct_size klienta. Kompilacja i kontrole
  logiki na zapisanych/modelowych danych nie zastępują odbioru F8 w grze.

- Rejestr 256 list poleceń nie może zatrzymywać wszystkich obiektów przez całą
  sesję. Przed arm i przed brakiem miejsca zwalniaj wyłącznie wpisy, dla których
  nasz pin COM jest ostatnim właścicielem. Żywe historie i generacje zachowujemy;
  finalny Release wykonuj poza mutexem rejestru. Dokładnie 256 poprawnych wpisów
  nie jest przepełnieniem; błąd oznacza dopiero nieudaną rejestrację kolejnej listy.
  Nie dodajemy hooka Release; stosujemy istniejący wzorzec własności hosta.
- Pierwszy błąd śledzenia w próbie pozostaje do jej końca. Powody 167..170
  rozdzielają brak miejsca na listę, limit zasobów listy, globalny limit stanów
  i błąd alokacji. Zwolnienie wpisu nie uzdrawia już odrzuconej próby.
- Limit 64 podzasobów jest obowiązującym limitem, także gdy następna bariera
  odbuduje stan. 65. odrębny podzasób podczas capture ustawia trwały reason=171
  (subresource_limit). Powtórny wpis istniejącego podzasobu nie przekracza limitu.
- evaluation_linked zatwierdzaj dopiero po powrocie z Evaluate i pełnej kontroli
  frame/view/token/viewport/listy oraz niezmienności stałych i tagów. Każde
  kolejne Evaluate unieważnia poprzedni dowód. Wewnętrzny token zakończenia
  identyfikuje konkretne wywołanie; jego serial nie zeruje się przy rearm.
  Zakończenie sprzed anulowania/rearm ani starsze/nakładające się wywołanie
  nie może zatwierdzić innej próby. Oryginał wywołuj bez naszych mutexów;
  nie zagnieżdżaj g_slMutex i mutexu masek. Lifecycle 0/1/2 zachowują swoje okna.
- Przy krytycznym odrzuceniu skopiuj szczegół błędu przed anulowaniem hosta:
  request/faza, frame/fence, wynik API, status i nazwany reason obu audytów,
  draw i generacja. Log sukcesu w writerze nie zastępuje logu ścieżki błędu.
  Nie przypisuj historycznemu ogólnemu komunikatowi przyczyny, której nie zapisał.

## Odroczone stany, aliasing i odczyt depth — 0.29.0

- Aktualny host cvdc.33 / camera API 7 / JSON35. Zachowuj prefiksy API4/API5/API6.
- Native first-use nie jest jawną barierą. Certyfikat wymaga źródła TextureRef/COM,
  kontekstu/generacji przed i po resolverze, rzeczywistego przejścia albo no-op
  oraz kolejności prefix/body z ExecuteCommandLists. Nie zgaduj COMMON, nie
  zastępuj submission kolejnością CPU ani późniejszą globalną obserwacją.
- Scalanie może rozszerzać flagi odczytu po nagraniu body. Nigdy nie wstawiaj
  local -> COPY_SOURCE -> local na oryginalnej teksturze tylko na podstawie
  lokalnego first-use. Wspólny compute Load/asuint zapisuje do prywatnego UAV R32_UINT.
  Oryginalne tekstury odczytu nie zmieniają stanu; wymagaj znanego NPSR.
- Przywracaj także compute descriptor tables: zmiana heaps unieważnia obie
  domeny. Graphics root ograniczony do potwierdzonego root gry 2.5, zawierającego
  wyłącznie tables (oba creatory w engine_250.hpp). Innego layoutu nie zgaduj.
- Claim i odcinki dowodu wliczaj do 131072 wpisów; nie podnoś limitów 256 list,
  1024 zasobów/listę, 64 podzasobów ani 512 MiB GPU. Przepełnienie odrzuca próbę.
  Utrata historii, split i aliasing nie są naprawiane samym odczytem native map.
- correction_verified wymaga trzech state_proofs oraz wszystkich dotychczasowych
  porównań/markerów/fence/kamery/Evaluate. Równe piksele nie zastępują dowodu.
  Statusy i nazwane przyczyny zapisuj jawnie. WARP/modelowe sprawdzenie nie jest
  dowodem działania tej drogi w grze. Nie deklaruj odbioru bez nowego F8.

- Stan po aliasingu wymaga faktycznie wykonanego natywnego reseed, kontroli
  TextureRef/COM, kontekstu/listy/generacji i zaobserwowanej bariery. Natywny
  wynik zero jest obserwacją wykonanej funkcji, nigdy domyślnym COMMON.
- Pochodzenie aliasu wymaga indeksu w pending array, pełnego payloadu, bieżących
  ptr/count, tego samego COM/generacji i callera flush3E3BDB. Zużywaj wpis raz;
  callback bariery unieważnia pozostałe świadectwa slotów tej listy. Ledger
  zasobów/list pozostaje w istniejących budżetach. Niekwalifikowany wildcard
  nadal unieważnia całą historię. Kwalifikacja źródła nie dowodzi heap nonoverlap.
- Rozpoznane native aliasy tekstur i buforów unieważniają stan wskazanych ID.
  Nie kasuj stanu innej tekstury wyłącznie przez taki zweryfikowany alias.
  Wymagaj nadal jej własnego TextureRef, stanu, grafu, klatki i dowodu GPU.
- Brak wpisu plane0 przy znanym plane1 nie jest split plane0. Split i utrata
  historii plane0 pozostają blokadą; 65. wpis także na drodze preserve0 musi
  odrzucić próbę. Pusta native map(count=0) nie ma ważnych starych buckets.
- In-place resolution jest kotwicą w nagraniu, nigdy self-edge submission DAG.
  Wymagaj globalnego źródła, wcześniejszej krawędzi transferu, zgodnego wyniku
  oraz bariery/no-op i submission. Późniejszy stan prefixu nie może unieważnić
  wymagania body. Nie certyfikuj bariery dopisanej po snapshotcie na tej samej liście.
- Prywatne dispatch camera/palette/constants/merge odtwarzają dokładny compute
  root i tables po heaps. Dopuszczaj native tables-only root device+1410640
  (creatory108C954/2FA4C28); innego layoutu nie zgaduj. Zachowuj osobną kopię
  Binding przed obserwowanymi wywołaniami; referencja zostanie nadpisana.
  Bezpośrednie odtworzenie nie zmienia natywnych cache root silnika.
- ExecuteBundle unieważnia również wiedzę o PSO/topologii/heaps/compute;
  ponowne związanie graphics root nie uzdrawia pozostałych pól. Budżet512MiB
  obejmuje rzeczywiste committed allocation sizes także bazowych zasobów maski.

## Wspólny compute odczytu głębi — 0.29.0

- Jedna implementacja CS obsługuje wejście producenta i rzeczywiste wejście DLSS.
  Nie przywracaj dawnego technicznego VS/PS jako fallbacku. Oryginalny replay
  ModifyDepth nadal używa shaderów gry i zachowuje osobne kontrole grafiki,
  w tym rzeczywistą topologię TRIANGLELIST oraz zgodność PSO z drawem.
- Compute nie wymaga IA topology/viewport/scissor/OM i ich nie zmienia. Zmienia
  PSO, compute root i heaps: odtwórz je oraz znane GS/CS tables. Dopuszczaj tylko
  audytowany tables-only CS root lub jawnie zaobserwowany unset po Reset/ClearState.
  Brak wiedzy po bundle nie jest unset. Predykacja i aktywne queries blokują odczyt.
- Preflight ocenia wszystkie właściwe warunki czytnika przed pierwszą komendą;
  API7/JSON35 zachowuje evaluated/failed oraz opis zasobu osobno dla obu wejść.
  evaluated=0 oznacza not_attempted. Nie myl braku snapshotu z różnicą pikseli:
  producer_tag_comparison_performed=false wymaga null dla liczby różnic w JSON.
- Prywatny UAV przechodzi do COPY_SOURCE i wraca do UAV; stan źródła pozostaje
  niezmieniony. Pełne porównania bitów, pochodzenie stanów, graf, fence, markery,
  budżety i tolerancje pozostają obowiązkowe. Test GPU poza grą nie kończy odbioru.

## Stosowalność obserwatora palety — 0.30.0

- Host cvdc.34, skinning API10, camera API7, JSON36. Nowe zapytanie
  skinning_draw_status jest dopisane do końca rg_host. Legacy skinning_snapshot
  i rozmiar rg_skinning_sample pozostają bez zmian; stary klient nie dostaje
  pozornej poprawnej próbki. Kolektor wymaga dokładnej tożsamości hosta.
- Nie każdy draw należący do NPC odczytuje paletę kości. Oczekiwany brak próbki
  może mieć status not_applicable_to_palette_observer TYLKO z osobnym świadectwem
  aktualnego drawu: oryginalny PSO, audytowany VS, IA/layout i związany stream,
  brak GS/HS/DS/SO, właściwa instancja węzła grafu, frame/view/list/generacja.
  Klasyfikacja powstaje przed prywatnymi przebiegami i nie pochodzi z appendu.
- Bieżący wąski katalog obejmuje dwa zweryfikowane MeshStatic VS zapisane
  w manifeście. Nie rozszerzaj go przez nazwę ubrania, brak rekordu czy sam brak
  hasha w katalogu skinningu. Nieznane ścieżki pozostają jawnie niepewne.
- Nie używaj reason whitelisty maski jako kwalifikacji palety: kontrola maski
  może zakończyć się przy PS przed sprawdzeniem geometrii. Klasyfikacja jest
  od niej niezależna; ta zmiana nie dopuszcza nowych materiałów do maski.
- Tylko RG_E_UNAVAILABLE i poprawne świadectwo mogą oznaczać oczekiwany brak.
  FULL/ARG, obcy klient, nieważny callback/indeks/epoch, błędy rejestracji,
  konflikty i braki wymaganych próbek pozostają błędami. Istniejące rekordy
  zachowujemy i kontrolujemy także przy drawach bez odczytu palety.
- Epoch zamrażaj na początku callbacku, przed klasyfikacją. Re-arm/anulowanie
  nie może przydzielić staremu drawowi nowej epoki. Nie usuwaj wcześniejszych
  odrzuceń po udanym resolve GPU. Not_applicable nie jest dowodem pozy GPU,
  braku rigu ani braku wcześniejszego przetwarzania compute.
- collection_events zapisuje NPC/draw/generację/mesh, wynik zapytania, świadectwo
  VS/layout oraz pierwotny status/stage/sequence. Brak wartości eksportuj jako
  null. Dziennik obejmuje obserwowany zbiór, także osoby poza końcową maską.
  Pojemność wektora liczy się do CPU64MiB. Próbkę rozlicz przed ewentualnym
  wzrostem dziennika; overflow odrzuca capture i zatrzymuje dalsze kopiowanie.
- Poprawka kwalifikacji nie rozwiązuje wyczerpania natywnej puli BufferRef.
  Nie deklaruj naprawy awarii ani odbioru w grze na podstawie prób poza silnikiem.

## Uzgodnienia przed wykonaniem

- Przed implementacją omów z użytkownikiem sposób wykonania, architekturę,
  dobór technologii, podział na foldery i nazwy plików objętych zadaniem.
- Działaj w ramach zaakceptowanych ustaleń. Nie pytaj ponownie o decyzje,
  które już zapadły, jeśli nie pojawiły się nowe okoliczności.
- Zmiany tych ustaleń oraz rozszerzenie zakresu omów przed ich wykonaniem.
- Gdy istotna decyzja jest niejasna, zadaj konkretne pytanie zamiast zgadywać.
- Omawiaj decyzje po kolei. Pisz krótko, tak aby użytkownik mógł się do nich
  odnieść; nie przedstawiaj jednocześnie rozbudowanego katalogu propozycji.
- Nie narzucamy zasady jednego zadania naraz. Kilka zadań może być realizowanych
  w ramach wcześniej uzgodnionego zakresu i sposobu wykonania.

## Podział repozytorium

- `mod/` — kolektor, wspólny build oraz `third_party/REDGraph/` jako zależność.
- `processor/` — przyszła aplikacja Python do przetwarzania danych offline.
- `docs/` — specyfikacja, dokumentacja i uzgodnione decyzje projektu.
- `STATUS.md` — aktualny stan funkcji, potwierdzony zakres walidacji i kolejne kroki.
- `reports/` — lokalne raporty eksperymentów i ich wyniki, wyłączone z Gita.
- `AGENTS.md` — zasady pracy agentów dla całego repozytorium.
- `.gitignore` — wykluczenia plików lokalnych i generowanych.

Zachowuj wyraźną granicę między modem a aplikacją Python. Nie twórz pustych
folderów ani plików na zapas. Folder `processor/` powstanie przy rozpoczęciu
prac nad aplikacją. Dalszy podział i nazwy plików wymagają omówienia.
Nie przenoś istniejących dokumentów bez uzgodnienia.

## Styl kodu prototypowego

- Pisz prosty, czytelny kod odpowiedni do skryptowego i prototypowego charakteru
  projektu. Nie buduj rozbudowanej architektury na potrzeby hipotetycznej przyszłości.
- Preferuj sensowne funkcje i bezpośredni przepływ danych.
- Używaj klas, gdy rzeczywiście porządkują stan, czas życia zasobów lub
  odpowiedzialności. Nie twórz klas będących jedynie opakowaniem funkcji
  ani abstrakcji, które nie ułatwiają zrozumienia kodu.
- Dziel pliki na logiczne sekcje za pomocą czytelnych komentarzy, gdy pomaga
  to w nawigacji. Nie rozbijaj kodu na wiele drobnych plików bez potrzeby.
- Komentuj sens funkcji, ważne założenia, nieoczywiste operacje i kluczowe miejsca
  integracji z grą. Nie opisuj komentarzami oczywistych instrukcji.
- Prostota nie zwalnia z poprawnej obsługi błędów, zasobów i bezpieczeństwa
  odczytu danych silnika. Nie ukrywaj brakujących danych ani nie zastępuj ich
  zgadywanymi wartościami.

## Weryfikacja i testy

- Nie dodawaj testów automatycznych domyślnie ani dla samego pokrycia kodu.
- Jeśli proponujesz test, wskaż konkretne ryzyko lub zachowanie, które sprawdza,
  i uzgodnij jego dodanie z użytkownikiem. Nie twórz testów powtarzających
  implementację lub sprawdzających wyłącznie oczywiste wartości.
- Na początek mod weryfikujemy przez kompilację oraz sprawdzenie działania
  w grze odpowiednio do zmiany. Sama kompilacja nie potwierdza poprawności runtime.
- Informuj, co rzeczywiście sprawdzono, jaki był wynik i czego nie sprawdzono.
  Nie deklaruj wykonania testu w grze, jeśli go nie przeprowadzono.

## Porządek i Git

- Zmiana nie jest ukończona, dopóki pozostają po niej zbędne elementy starego
  rozwiązania. Przy zastępowaniu sposobu działania usuń nieaktualny kod,
  konfigurację, pliki i wygenerowane artefakty poprzedniego podejścia oraz
  zaktualizuj dokumentację i odwołania. Nie utrzymuj dwóch rozwiązań równolegle
  bez wyraźnego uzgodnienia. Przed uznaniem etapu za gotowy sprawdź także
  ignorowane katalogi robocze, nie tylko diff Gita. Sprzątanie ogranicz do
  zastępowanego rozwiązania; zachowaj dane użytkownika i niezwiązane zmiany.
- Nie zostawiaj tymczasowych skryptów, plików roboczych ani innych pozostałości
  po pracy. Narzędzia utrzymywane w projekcie wymagają uzasadnionej roli
  i uzgodnionego miejsca.
- Buildy, logi, zrzuty danych i wyniki przetwarzania nie trafiają do Gita.
  Utrzymuj `.gitignore` adekwatny do faktycznie używanych narzędzi i ścieżek.
- Po wydaniu lub odbiorze aktualizuj `STATUS.md` w miejscu. Rozróżniaj
  wyniki testów poza grą, odbiór w grze i kwalifikację datasetu. Szczegóły
  pojedynczych prób zapisuj lokalnie w `reports/`.
- Nie ignoruj globalnie formatów danych takich jak JSON, PNG czy BIN:
  mogą zawierać potrzebną konfigurację lub uzgodnione przykłady.
- Zachowuj w repozytorium manifesty zależności i lockfile używanych narzędzi.
- Nie nadpisuj ani nie usuwaj niezwiązanych zmian użytkownika. Nie wykonuj
  przy okazji zadania nieuzgodnionych porządków i refaktoryzacji.
- Przed zakończeniem sprawdź diff i status repozytorium. Krótko podsumuj
  zmienione pliki, przeprowadzoną weryfikację oraz pozostałe ograniczenia.

## Zapis wejścia ModifyDepth i dziennik głębi — 0.31.0

- Host cvdc.35 / camera API8 / JSON37. Nowe funkcje API są dopisane na końcu
  `rg_host`; stary prefiks oraz kontrole, budżety i tolerancje pozostają zachowane.
- `modify_depth_input.dds` zachowuje bity istniejącej, zweryfikowanej markerem
  kopii compute wejścia producenta. `modify_depth_difference.dds` to R32_UINT
  0/1 z porównania wszystkich słów float32 do zapisanej geometrii. Licznik musi
  zgadzać się z pełnym audytem; brak epsilon, konwersji float i dopasowywania.
  Zamrożone słowa b0/b1/b6/b12 pochodzą z kopii GPU tej samej próby.
- Dziennik działa dla ostatecznie wybranej klatki, od uzbrojenia przed grafem,
  obejmując wszystkie workery, niezależnie od zakresu właścicieli NPC. Nie zaczynaj
  zbierania dopiero w callbacku ModifyDepth i nie kończ go według kolejności CPU.
  Własne replay są wyłączone z obserwacji; hooki przekazują oryginalne argumenty.
- Zasoby mają pojedyncze COM pins, zwalniane przez retire. Dziennik jest ograniczony
  do 4MiB wpisów, 1024 zasobów i 8192 węzłów. Pojemności, druga robocza kopia
  mapy grafu i kopie klienta liczą się do istniejących CPU64MiB. Overflow odrzuca
  całą próbę, bez obcinania dziennika. Pliki podlegają atomowemu zapisowi,
  sprawdzeniu wolnego miejsca i bezpiecznemu sprzątaniu nieudanej próby.
- Porządek GPU wynika z zatwierdzonych krawędzi typu1. W obrębie jednej grupy
  wolno użyć porządku komend tylko na tej samej niezerowej generacji listy.
  `member_order` jest opisem struktury grupy, nie dowodem kolejności workerów.
  Nigdy nie sortuj różnych list przez CPU record_id. Nie eksportuj adresów.
- Związany DSV i draw to potencjalny zapis, nie dowód zmiany piksela. Unknown
  DSV/PSO, bundle, alias lub render pass pozostają jawne w coverage/statusach.
  `target_matches` true/null rozróżnia konkretny zasób od nieznanego celu.
  Nie uznawaj dziennika za pełny certyfikat przyczynowości GPU. Dotychczasowe
  markery i fence potwierdzają obrazy; nie rozszerzaj tego na wykonanie każdego
  wpisu. Reason132 i correction_verified pozostają niezależne od diagnostyki.

## Oddzielne domeny depth i kanoniczna pozycja — 0.32.0

- Host cvdc.36 / camera API9 / JSON38. Nowe pola rg_camera_depth są sufiksem;
  wrapper finalizuje nową przyczynę na wszystkich wcześniejszych wyjściach,
  również Map/marker/extent/overflow. Nie zmieniaj prefiksu ani starego API.
- producer_chain_verified dotyczy zamrożonego wejścia rzeczywiście związanego
  ModifyDepth, oryginalnego replay i wejścia Evaluate. Wymagaj pełnych porównań,
  markerów/fence, frame/view/grafu, źródłowej tożsamości, znanych stanów,
  jednego producenta, stałych/kamery/mapowania i poprawnych wartości depth.
  Kamera kolektora potwierdza własny producer_chain_gpu_link_verified dopiero
  po całej kontroli GPU/SL, osi, pozycji, projekcji i jittera.
- Zachowuj znaczenie correction_verified oraz gpu_link_verified: różniący się
  późniejszy snapshot nadal nie jest nimi potwierdzony. Nowa flaga wcześniejszej
  domeny nie zastępuje flagi późniejszej geometrii. Relacja0/1/2/3 i pełne różnice
  pozostają jawne. Różnica nie jest dowodem konkretnego piszącego drawu; nie
  twórz wyjątków dla hasha broni, miejsca kadru, zakresu0.9 ani nazwy węzła.
  Inny zasób pozostaje niepotwierdzony (reason178); nie zgaduj jego pochodzenia.
- Kanoniczna pozycja: audytowany current GPU b1 row38, int32 -> float32 * 2^-17,
  dokładnie jak native SetStreamlineConstants7ee736..773 i publiczny payload.
  Wymagaj równości bez epsilon; nawet różnica1ULP nie przechodzi. Źródłową kamerę
  nadal wiążą pełne kontrole projekcji/cb12/osi/frame/draw. Translacja macierzy
  odwrotnej i dawny limit są diagnostyką, nie źródłem kanonicznej pozycji.
  Zapisuj wszystkie błędy przed decyzją; NaN/Inf mają null i brak potwierdzenia.
- Shaders.h zeruj, ale same zera nie są dowodem znanego etapu. Propaguj has;
  nie kopiuj/eksportuj hasha bez bitu obecności. shader_hash_known_mask zajmuje
  dawny padding zdarzenia x64; sizeof160 i offset156 są sprawdzane statycznie.
  Nie zwiększaj stride starej tablicy API ani nie używaj null jako whitelisty.
- Żaden z tych certyfikatów nie dowodzi dokładnej zgodności temporalnego DLSS
  ani późniejszych materiałów z wcześniejszym depth. Obrazy i maski są surowe;
  nie dopasowuj ich pikseli, wartości ani offsetów do wyniku audytu.

## Walidacja ID przy VRS i tokeny Streamline — 0.36.21

- Host cvdc.60, camera API11, JSON55. Nie zmieniaj cieniowania gry ani
  tolerancji głębi, aby obejść efekt VRS. Dodatni tag ID z ważnymi głębiami
  można zachować przy niezgodności wyłącznie wtedy, gdy natywny GPU resolve
  replayu potwierdza w tym samym pikselu dokładnie tę samą etykietę i klatkę.
  Brak lub konflikt dowodu i niepoprawne głębie zachowują status niepewny.
  Replay jest wewnętrzną zależnością ID, niezależnie od opcji zapisu pliku.
  Kontrola native→post, dowód DSV, grafu, markerów i limitów nadal obowiązują.
- Pasywne wywołania fabryki tokenu na dwóch audytowanych callsite 2.5
  potwierdzają jawny indeks klatki Set i Evaluate oraz rzeczywisty przekazany
  obiekt. Sam adres tokenu może zmienić się dla tego samego indeksu albo
  zostać użyty ponownie. Wymagaj stabilnej generacji slotu, indeksu, viewportu
  i okna; nie wywołuj metod FrameToken ani nie czytaj prywatnego układu.
  Zachowuj poprzedni prefiks API i wszystkie kontrole kamery GPU/SL.
- Liczniki in-flight oryginalnych Set/Tag obejmują zmianę okna. Zmiana
  obserwacji podczas Evaluate albo niejednoznaczny zapis stałych lub tagów
  blokuje dowód. Nie utrzymuj własnej blokady przez oryginał. Nieobserwowany
  Set lub Tag można uznać za niezależny tylko przy potwierdzonym innym
  numerze klatki lub viewportu przed i po oryginalnym wywołaniu. Nie
  nadpisuj wyników zakończonych epok późniejszymi obserwacjami. Log i JSON
  zachowują powód, licznik prób oraz potwierdzone indeksy bez wskaźników.

## Rejestr deskryptorów i właściciele statyczni — 0.36.22

- Host cvdc.61, owner API2, diagnostyka wiązań ID v2, JSON56. Rezerwuj sloty
  zgodnie z deklarowaną pojemnością obserwowanych stert RTV/DSV; 1 048 576
  na typ i 4096 stert łącznie. Obserwator życia sterty/zasobu nie posiada
  referencji do obiektu D3D. Kopie współdzielą znacznik życia zasobu.
  Zwolnienie zasobu unieważnia każdy opis, a zwolnienie sterty odzyskuje
  jej pojemność. Nie odgaduj metadanych z uchwytu CPU i nie usuwaj działających
  wpisów tylko dlatego, że sesja jest długa.
- Przy OM zamrażaj DSV i rewizje wpisów pod tą samą blokadą co rzeczywista
  operacja i zapisy/kopie deskryptorów. Przywracaj prywatne uchwyty ID wyłącznie
  dla aktywnej klatki lub udowodnij niezmienność rewizji wszystkich oryginalnych
  uchwytów przez prywatny replay i restore. Hair stencil i audyt ModifyDepth
  korzystają z zamrożonego, żywego DSV. Nie przywracaj retargetowanego uchwytu.
- Rejestruj statyczny komponent przez audytowany `entMeshComponent::CreateRenderingProxy`,
  obserwowany setup oraz tożsamość wątku, komponentu i init na stosie odzyskanym
  przez RtlVirtualUnwind. Późniejsze sprawdzenia właściciela wymagają tej samej
  generacji proxy i aktualnego ownera komponentu. Nie wybieraj po nazwie
  wyposażenia ani hashu. Obserwacja skinningu i dowody world pozostają dla
  zweryfikowanych źródeł skinned. Zakres statycznych komponentów wymaga odbioru w grze.

## Przygotowanie PSO i pokrycie wyposażenia — 0.36.23

- Host cvdc.62, mask API8, renderer ID API4, JSON57. Przygotowanie wariantu
  od rejestracji źródła ma ograniczoną kolejkę i koszt. Układ instancji
  skinningu służy wyłącznie priorytetyzacji. Nie kompiluj wariantu ID na
  wątku normalnego drawu. Zimny wariant można usunąć tylko z cache i po
  ukończonym fence, zachowując priorytet aktywnego zrzutu. Diagnostyka
  stanów nie przypisuje późniejszej gotowości do wcześniejszego drawu.
- Ponów najwyżej dwa zrzuty z oczekującym potokiem kandydata NPC, w tym
  samym terminie wyboru klatki. Jeśli zbieramy pozę, wymagaj świeżej próby
  wstępnej i epoki obserwacji po wygaszeniu poprzednich źródeł. Nie używaj
  ponownie starego zakresu watch, kopii GPU, obrazów lub wyniku grafu pozy.
- Klasa opaque_wave_class opiera się na faktycznym DXIL i PSO, z audytowanym
  clip distance, WaveActiveBitOr, pełnym układem GBuffer i brakiem discard,
  UAV, blend i shader depth. Zachowuj oryginalny VS/PS i budżet replay.
  Wymagaj węzła przed native copy, rzeczywistych związanych widoków i
  tożsamości DSV sprawdzonej także na końcowym readback. Weryfikacja dwóch
  par poza grą nie dowodzi pokrycia wszystkich shaderów.
- Raw fragment API3 rozróżnia nienadpisany clear od tagu tła przez sentinel
  poza ważnym zakresem głębi. Legacy API2 zachowuje poprzednią wartość clear.
  Liczniki różnic i okresu ditheringu opisują obserwacje. Nie zmieniaj
  etykiet pikseli, oryginalnego discard ani tolerancji głębi na tej podstawie.
- Użytkownik uzgodnił, że widoczna geometria przezroczystych szkieł należy
  do NPC niezależnie od krycia. Przebieg transparent wymaga odrębnego dowodu
  związania, głębi (używa innego DSV w 2.5), pokrycia i zsynchronizowania
  z native/post. Nie powtarzaj distortion zapisującego UAV, nie przenoś
  etykiety z przypuszczalnej geometrii ani nie rozstrzygaj arbitralnie
  konfliktu właścicieli. Bieżące wydanie obserwuje zakresy transparent
  pasywnie, z jawnym statusem braku kompozycji masek.

## Kwalifikacja materiału, widoczność i cykl życia PSO — 0.36.24

- Host cvdc.63, mask API9, renderer ID API5, prewarm API3, JSON58.
  Dopuszczaj 3/4 celowy GBuffer WaveActiveBitOr według rzeczywistego kodu
  i stanu, z audytowanym discard przed wave tylko dla 4RT. Wymagaj zapisów
  materialnych RTV, także przy IndependentBlendEnable. Sam velocity i
  wyłączone zapisy nie dowodzą pokrycia. Odrzucaj również przebiegi bez
  zapisów koloru i głębi. Zachowaj oryginalne VS/PS, DSV,
  rank i wszystkie kontrole grafu. Podzielony draw wymaga rate 1 dla
  wszystkich strumieni per-instance i braku SV_InstanceID.
- Mapa etykiet obejmuje wszystkich zarejestrowanych NPC. Zbiór animacji
  pozostaje oddzielny i konserwatywnie uwzględnia statyczne/morph komponenty
  oraz niepewność ruchu. Przy braku właściciela w mapie zero dopuszczaj
  wyłącznie dla potwierdzonego typu non-NPC. Typ pochodzi z cache z wątku
  gry; brak danych/konflikt/konkurencja o blokadę oznacza unknown.
  Uwzględniaj mapy etykiet, przypięte uchwyty i rejestracje źródeł w limitach.
- Wymagana widoczność adnotacji jest sumą dodatnich etykiet replay post
  i głębiowo potwierdzonego ID post, gdy wybrano maskę ID. ID native
  z pozą wymaga wewnętrznego resolve post. Używaj jednego zbioru NPC do
  rigów, szkieletu, nakładki i kontroli kompletności. Konflikt pikseli
  zachowuj w diagnostyce, nie zmieniaj źródłowej etykiety.
- Prewarm analizy replay nie kompiluje wariantów ID przy samym replay.
  Przejściowe ograniczenia kolejki i cache wpisów mogą wywołać do dwóch
  retry w pierwotnym terminie. Przy pozie restartuj próbę wstępną oraz
  watch. Trwałe braki źródła i błędy kwalifikacji raportuj osobno.
- Każdy źródłowy PSO identyfikuj markerem na rzeczywistym obiekcie i
  nieposiadającym referencji do źródła obserwatorem życia. Przypnij moduł
  hosta przed założeniem obiektu COM. Usuwaj wygasłe wpisy z zachowaniem
  własności workera i retire zasobów GPU. Przy przejściowym limicie klonów
  zachowaj opis żywego źródła do późniejszego replay. Dla dowodu zapisu głębi korzystaj
  z metadanych rzeczywistego PSO, ponieważ wpisy historycznego census
  mogą dotyczyć już zwolnionego adresu.
- JSON58 rozróżnia raw zero-clear, tło, unknown i dodatnie etykiety,
  konflikty oraz niejednoznaczność w native i post. Transparent v2
  zachowuje status grafu, liczby węzłów, rzeczywiste write masks, flagi
  draw/owner i pełniejszy stan DSV. Reguła widocznego szkła jest uzgodniona,
  kompozycja masek czeka na osobny dowód D32. Testy A/B poza grą nie
  zastępują odbioru w długiej sesji.

## Pokrycie depth prepass, zakres watch i diagnostyka ditheringu — 0.36.25

- Host cvdc.64, mask API10, coverage diagnostic API1, JSON59. Dopuszczamy
  także 3RT GBuffer z audytowanym discard przed WaveActiveBitOr. Kwalifikacja
  masek pozostaje ogólna według DXIL/PSO i rzeczywistych wiązań.
- Klasa depth-only wymaga 0RT, GE/zapis ALL, ścisłego audytu VS/PS,
  bezpiecznego podziału, niewarunkującego pokrycia stencil, rzeczywiście
  związanego żywego DSV z jawnym DEPTH_WRITE, jednoznacznego DepthPrepass
  przed native copy i tożsamości końcowej głębi. Dowód geometryczny nie
  potwierdza niezależnego materialnego pokrycia RGB. Blended pozostaje
  diagnostyką i wymaga osobnego dowodu materialnego do kompozycji masek.
- Do watch dołączaj rzeczywistych wstępnych właścicieli drawów głównego
  widoku z tożsamością NPC i generacją rejestracji. Zachowuj mapy na każdym
  etapie. Przy braku obserwacji końcowo widocznego ID jedno retry może
  włączyć brakującą tożsamość w nowej próbie wstępnej i epoce. Wspólny
  limit dwóch retry, priorytet oczekujących PSO i termin pozostają.
  Zapis pozy dotyczy tylko końcowo widocznych NPC, z kontrolą kompletu.
- Coverage API1 tylko w finalnym zrzucie z wymaganymi diagnostykami lub ID.
  Limit 4096 zakresów. Dither GPU tylko z MaskDetails, do 32 prób i 4 MiB
  committed buffers + 64 KiB sterty. Audytowane dokładne PS służą wyłącznie
  obserwacji rzeczywistych b0/b7/t67. Odczyt t67 wymaga PSR+NPSR wszystkich
  potencjalnych warstw, żywego widoku, prywatnego odtworzenia SRV, pinu,
  dwóch markerów i niezmienionej rewizji źródłowej do readback. Zachowuj
  stany i przywracaj graphics/compute tables oraz PSO. Nie zmieniaj discard,
  nie wypełniaj pikseli z tekstury noise. Przy jednoczesnej diagnostyce
  MaskDetails i ID zapisuj oryginalne raw fragmenty przed resolve, w
  R32G32_UINT i dotychczasowym limicie obrazów oraz atomowego zapisu.
- Rejestr t67 jest ograniczony do 4096 potencjalnych widoków i 4096 stert.
  Zachowuj marker życia i rewizję po każdym zapisie lub kopii; odzyskuj
  wygasłe wpisy. Hooki OM SetBlendFactor, SetStencilRef i same-pointer
  List8 FrontAndBackStencilRef są w slotach 23, 24 i 81 SDK; Reset, ClearState
  i ExecuteBundle unieważniają dynamiczne obserwacje. Brak dowodu = null.
- D32 transparent wymaga rzeczywistej aktywnej prośby RTUse i podwójnie
  zgodnej identyfikacji holdera z żywym DSV. Cztery opcjonalne dowody
  odroczonego stanu mają osobne sloty. Zachowuj przyczyny odmowy również bez
  ID dowodu. Obserwacja grafu i GPU A/B hologramu nie uprawniają jeszcze do
  finalnej kompozycji maski. Odbiór D32, koloru, konfliktu i przenoszenia
  do post pozostaje osobnym etapem runtime.

## Materiały, t67 i D32 — 0.36.26

- Host cvdc.65, mask API11, coverage API2, JSON60. Wymagaj dokładnej
  zgodności buildu. Coverage v2 jest osobnym sufiksem za zachowanym API1.
  Dither v1 zachowuje tylko indeksy i liczniki dotyczące starych grup.
- Rejestr t67/materialnych Texture2D i Texture2DArray ma ograniczoną
  kompaktową ewidencję kopii w żywych stertach, 1M CPU + 2M visible
  slotów. Źródła noise i pozostałe materialne SRV mają osobne budżety
  4096 i 65536. Nie kasuj żywej kopii z powodu długiej sesji; każda kopia
  ma własną rewizję, identyfikator oryginalnego widoku i cykl życia.
  DXGI11 dopuszczaj z rzeczywistym mapping SRV, poprawną kopią i
  stanem wszystkich warstw. Bez dowodu pozostaw same stałe i powód.
- Wszystkie puste PS w DepthPrepass, także historyczne legacy, podlegają
  strukturalnej inspekcji signed VS. Wynik geometry-only nie zmienia
  etykiet materialnych. Zachowaj status lokalnego drawu i końcowej
  tożsamości DSV. Unikaj dodatkowego replay bez MaskDetails, nie retryuj
  zrzutu tylko z powodu niedostępnej opcjonalnej geometrii.
- DeferredDecals i Hair_Opaque rozpoznawaj po rzeczywistym zatwierdzonym
  grafie, nie po nazwie przebiegu materiałowego. Diagnostyczne klasy
  blend/bias/emissive/hair wymagają rzeczywistego DXIL, PSO, wiązań i
  write masks. Nie włączaj do maski pośredniej akumulacji włosów.
- D32 wymaga zaakceptowanego RTUseBegin właściwego SetRenderTargetsMain
  (`debf0c27`) z udowodnionym native callsite i kontekstem, aktywnego
  holdera plus rzeczywistego OM i jego rewizji. Pasywny unwind wymaga
  zgodnego PE, instrukcji i danych unwind. Zduplikowane legalne żądania
  innego tagu nie rozstrzygają o dowodzie D32. Kolor potwierdzaj osobno.
- ROI materiałowy wyłącznie w finalnym MaskDetails, do czterech prób,
  64×64, na oryginalnym drawie i w jawnym stanie docelowym. Wymagaj
  audytowanego pojedynczego COM draw i pełnego właściciela oraz dokładnego
  join z owner callback, frame/list/generation/graph/PSO/OM/revisions.
  Markery i fence potwierdzają obie kopie. Nie używaj ROI jako maski.
- D32 ROI wymaga actual R32_TYPELESS/D32_FLOAT, read-only, DEPTH_READ
  i NPSR, znanych root/PSO/heaps i gwarantowanej restauracji raw setterów.
  Nie przeprowadzaj bariery oryginalnego depth dla próby. Zachowuj
  dokładne bity przed i po drawie, a niepełny dowód jawnie odrzucaj.
  Native/post porównuj wyłącznie we właściwych domenach, zachowując
  istniejące tolerancje i clear0 jako osobną obserwację. Dowód lokalnego
  wkładu i równości depth wymaga nadal dowodu finalnej widoczności oraz
  właściciela przed kompozycją nowych etykiet.

## Powiązanie SRV z rzeczywistą stertą — 0.36.27

- Host cvdc.66, mask API12, coverage API2, JSON61. Rejestr dla SRV zachowuje
  dotychczasowe budżety, oryginalną rewizję widoku, rewizję kopii i obserwatora
  cyklu życia. Odczyt przy draw wiążemy z faktycznym obiektem shader-visible
  sterty, natywną tożsamością urządzenia listy i zgodnym właścicielem COM.
- Uzupełnienie rejestracji puli CPU/ring 2.5 opiera się na zweryfikowanych
  instrukcjach inicjalizacji i tworzenia, aktualnym urządzeniu, faktycznym
  obiekcie COM, typie, flagach i dokładnej pojemności. Obserwacja tych obiektów
  tylko synchronicznie po pomyślnym `GpuApi::InitDevice` i fladze gotowości.
  Nie odczytuj globalnych uchwytów stert w zwykłych hookach mutacji. Nie
  przypisuj wstecznego opisu slotom po późniejszym odkryciu sterty. Wymagaj
  aktualności markerów i zachowuj brak/konflikt jako jawny status.
- Sufiks `srv_registry_diagnostics` ma osobny ABI v1. Liczniki sesji z readbacku
  obejmują pochodzenie rejestracji i odmowy, wykorzystanie budżetu, zapisy,
  kopie oraz wyniki odczytu. Nie publikuj adresów urządzeń, stert ani zasobów.
  Odczyt t67 nadal wymaga udowodnionego stanu wszystkich warstw, markerów GPU,
  fence oraz tej samej żywej sterty, rewizji widoku i źródła. Nie zmieniaj
  shaderów ani etykiet na podstawie samego odczytu tekstury.

## Konflikty SRV, VRAM i VRS — 0.36.28

- Host cvdc.67, mask API13, JSON62. Registry v2, retirement i coverage VRS
  są osobnymi sufiksami, bez zmiany poprzednich ABI.
- Zakresy CPU deskryptorów są numerycznymi przedziałami nieprzezroczystych
  uchwytów. Rejestruj każdą żywą stertę osobno. Rozróżniaj nakładanie
  przedziałów od kolizji rzeczywistych slotów z tym samym stride i resztą.
  Potwierdź właściciela COM, marker cyklu życia oraz faktycznie związaną
  stertę. Przy kopiach wymagaj źródła CPU-only. Gdy docelowa sterta jest
  potwierdzona, aktualizuj tylko jej slot. Gdy nie jest rozstrzygnięta,
  unieważnij wszystkie pasujące sloty, zachowując pozostałe.
- Dopuszczamy dodatkowo wąsko audytowany kontekst rzeczywistych callsites
  CreateShaderResourceView i CopyDescriptors gry 2.5. Pasywny unwind
  potwierdza konkretne ramki alokatora, rejestry, aktywny payload i zgodność
  z nieposiadającym ticketem rzeczywistej puli z InitDevice. Odczyt lokalnego
  holdera służy wyłącznie porównaniu tożsamości. Nie wywołuj metod COM na
  surowym holderze ani nie czytaj globalnych pul podczas dowolnej mutacji.
  Utrata ticketu nie pozwala zastąpić go inną stertą o równym uchwycie.
- Ograniczona historia źródła CPU i jego kopii pozwala po późnej rejestracji
  odwołać niepewne dowody. Gdy nie można śledzić żywego zakresu, rejestr
  przestaje potwierdzać SRV. Snapshot epoch i wspólny lock obejmują t67
  oraz dowody materialne, także API1. Nie zmieniaj etykiet na ich podstawie.
  ModifyDepth i HairFullscreen korzystają z tego samego dokładnego rejestru
  t0, z odrębnym budżetem widoków depth. Zabroń historycznego lookupu
  po samym SIZE_T, zachowaj epoch przy końcowym potwierdzeniu źródła.
- Po zakończeniu poprzedniego przechwycenia alokacja czeka pasywnie na
  faktyczny reap zasobów GPU po fence. Przy anulowaniu zachowaj także
  kontrolę wygaszenia czytelników palet. Bramka ma timeout i jawny status.
  Streamline 39 (eWarnOutOfVRAM) nie daje certyfikatu projekcji. Wymagaj
  sukcesu Evaluate; loguj ostrzeżenie i odczyty budżetu.
- Pula 32 prób ditheringu ma rezerwę ośmiu na prepass i na pozostałe
  przebiegi. Obserwacja setterów VRS na rzeczywistym COM List5 zapisuje
  bazową stopę, combinery i status obrazu shading rate przy drawie.
  Reset/ClearState/ExecuteBundle unieważniają wiedzę. Brak odczytu obrazu
  oznacza brak pełnego dowodu stopy efektywnej; nie zmieniaj stanu VRS gry.
  A/B 0.36.28 potwierdza rozbieżność pokrycia przy różnych stopach prepass
  i GBuffer, bez dowodu rzeczywistej konfiguracji VRS w próbce 0.36.27.
  Nie wypełniaj etykiet na podstawie samego geometry-only/depth.

## Identyfikacja animowanego tłumu, t67 i VRS — 0.36.29

- Host cvdc.68, mask API14, JSON63. Surowe tagi owner raw API4, dither state API1
  i VRS map API1 stanowią osobne sufiksy bez zmiany poprzednich ABI.
- Odrzucenie całego capture przed publikacją wymaga rzeczywistego
  komponentu z audytowanego katalogu animowanego tłumu oraz oryginalnego
  tagu z pełnym dowodem grafu, markerów i fence, identycznego D32 i
  dokładnie równej dodatniej głębi piksela. Piny kończ na wątku gry.
  Podstawowe etykiety zachowują 0 dla tła i UINT32_MAX dla nieznanego.
  Brak dowodu widoczności nie potwierdza braku ciała.
- Stany t67 i VRS mogą pochodzić z audytowanego natywnego trackera przy
  jednoznacznym związaniu żywego zasobu z aktualnym kontekstem listy,
  znanym pierwszym i bieżącym stanie wszystkich wymaganych subresources,
  realnym prefixie submission i braku nieznanego aliasu/split/enhanced
  barrier. Utrata dowodu odwołuje payload. Zasoby pozostają przez retire.
  Porównania VRS nie zmieniają oryginalnej stopy ani masek.
- Budżet CPU hosta i kopii kolektora wynosi po 1 GiB (1 073 741 824 B).
  GPU 256 MiB. Zachowaj kontrole limitów, epoch, anulowania i kompletności.

## Odłożona diagnostyka awarii — decyzja użytkownika

- Użytkownik odłożył rozpoznanie crasha analizowanego na trasie/misji Motorbreath.
  Nie traktuj go obecnie jako blokady zakończenia PoC ani obsługi użytkowej.
  Nie przygotowuj testowych paczek, dodatkowych hooków ani prób izolacji tego
  problemu bez ponownego uzgodnienia. Kontynuujemy domykanie obsługi moda.
- Dotychczasowe raporty zachowujemy; przyczyna pozostaje nierozstrzygnięta.
  Nie oznaczaj awarii jako naprawionej ani winy kolektora/REDGraph jako dowiedzionej.


## Przygotowane ciała i odzyskiwanie pokrycia VRS — 0.36.30

- Host cvdc.69, mask API15 i JSON64. Owner raw API5 rozszerza bit30 o
  przygotowane ciała. Wymagaj spójnego snapshotu tożsamości/generacji,
  dokładnego katalogu (template, mesh, name, component CRUID, source CRUID)
  i unikalnego źródła entCorpseComponent root. Sama klasa loot nie dowodzi
  ciała. Wykrywaj tylko pozytywne piksele D32 z oryginalnego drawu
  potwierdzonego właściciela, przed atomowym zapisem wszystkich plików.
- W prywatnym przebiegu VRS materiału zachowuj oryginalne binaria VS/PS,
  kwalifikację DXIL, nieblendowane PSO, DSV i węzeł grafu. Używaj 1×1
  z dwoma PASSTHROUGH jedynie przy znanym poprzednim rate i combinerach,
  następnie przywracaj dokładny stan. Nie zmieniaj obrazu VRS. Prywatne
  wywołania DrawIndexedInstanced omijają diagnostykę oryginalnego drawu.
- W sparse zapisuj oddzielną głębię materiału, nie zastępuj głębi zwykłego
  replay. Uzupełnienie piksela native ID wymaga raw zero/clear, zgodnych
  dodatnich etykiet, unikalności i bitowo równej dodatniej głębi sceny,
  znanej tożsamości DSV i marker/fence. Pola proof API nie udowadniają
  faktycznego zapisu koloru w oryginalnym coarse draw ani pełnego pokrycia.
  Dodatkowy bufor jest rozliczany w budżecie i zwalniany przez retire.
- Dla t67 nie zastępuj nieznanego stanu stanem globalnym ani default C0.
  Niezależny tracker pierwszego użycia wymaga potwierdzonego braku
  bieżącego wpisu i nietkniętego dziennika listy, tożsamości holdera,
  pełnego stanu i verified submission. Brak dowodu jest jawny.
- Mechaniczny rig Minotaura identyfikuj wyłącznie po hashu zasobu i
  kompletnej uporządkowanej liście 68 nazw. To powód odrzucenia
  niehumanoidalnej pozy. Nie zmieniaj wymogu 66 kości humanoidalnych.

## Filtry datasetu i dowód oryginalnego VRS — 0.36.31

- Host cvdc.70, mask API16, JSON65. Drony i mechy potwierdzone przez typ
  rzeczywistego NPC albo dokładny audytowany rig są wyłączone z datasetu.
  Rejestruj ich tożsamość w masce, pomijaj ich obserwację skinningu. Dodatni
  piksel w końcowej masce odrzuca pełne przechwycenie. Frustum ani sama
  obecność encji na mapie nie wystarczają. Nie rozluźniaj profilu 66 kości.
- Stan BodyCarrying i mount gracza czytaj pasywnie przez kontrolowane RTTI.
  Aktywny stan podnoszenia/przenoszenia/odkładania ciała zatrzymuje próby,
  anuluje oczekującą publikację i podaje osobny powód. Seria zachowuje
  możliwość wznowienia. Nie dopisuj zależności od modów korzystających
  z tych samych publicznych interfejsów gry. Nie usuwaj obcych plików.
- Zastępujemy mechanizm kontrfaktycznego 1×1 z 0.36.30. Współdzielony replay
  w oryginalnej stopie VRS zapisuje niezależną głębię materiału wyłącznie
  dla zweryfikowanych GBuffer, dokładnego DSV, stanu VRS i grafu. Nie wymuszaj
  stopy ani nie odczytuj piksela prepass jako dowodu pokrycia materiałem.
  Material recovery v2 wymaga dotychczasowych kontroli D32 i właściciela.
  Raw clear bez dowodu pozostaje jawny. Bez kompletności obserwacji
  materiałów nie usuwaj etykiet replay na podstawie samego braku dowodu.
- Hair_Opaque 4RT EQUAL/KEEP dopuszczaj z audytowanym DXIL zachowującym
  SV_Position.z w SV_DepthLessEqual i rzeczywisty discard, po A/B GPU.
  Zachowaj dokładną płaszczyznę stencil oraz stare reguły replay 3RT.
- Dowód uploadu t67 jest oddzielony od natywnego certyfikatu bieżącego
  stanu. Wymagaj aktualnej generacji zasobu i SRV, pełnych danych wszystkich
  warstw, potwierdzonego oryginalnego kopiowania, markerów i fence kolejki
  uploadu oraz kontroli późniejszych zapisów. Nie wymuszaj stanu oryginału,
  nie używaj tekstury z archiwum jako zastępczego dowodu runtime. Własne
  zasoby uploadowej obserwacji mają bezpieczną emeryturę niezależną od
  fence renderingu. Zachowaj istniejący reason natywnego trackera.
- Pusty zaobserwowany wynik ID ma osobny certyfikat w suffixie API, jasny
  status i jawne unknown/clear. Wymagaj pełnego, stabilnego rejestru NPC,
  prawidłowej niezależnej maski oraz braku pominiętych drawów znanego NPC.
  Wymagaj również rzeczywistej obserwacji właścicieli tej klatki i grafu
  przezroczystości. Nieznany pominięty draw nie pozwala potwierdzić
  pustej maski, gdy w rejestrze są kandydaci NPC.
  Nie generuj zastępczych zer dla nieudanego przechwycenia. Legacy API
  nie otrzymuje nowego pozytywnego certyfikatu DSV bez rzeczywistego drawu.

## Kwalifikacja strukturalna i katalog shaderów — 0.36.32

- Host cvdc.71, mask API16, JSON65. Kwalifikacja kryjących włosów 3/4 RT
  i zwykłych nieblendowanych materiałów opiera się na faktycznym DXIL,
  oryginalnym PSO i wiązaniach. Zachowuj wszystkie instrukcje discard;
  ich liczba nie stanowi dowodu bezpieczeństwa. Hair_Opaque wymaga
  dokładnego raster Z w SV_DepthLessEqual i pełnych wyjść materiałowych.
  Jeżeli zapis głębi nie leży w bloku wejściowym, potwierdź dominację
  pojedynczego powrotu przez blok zapisu na rzeczywistym CFG. Brak dowodu
  blokuje wariant. Stencil EQUAL/KEEP i ALWAYS/REPLACE sprawdzaj z PSO,
  nie wyprowadzaj go z liczby discard. Zachowuj przy draw wszystkie
  dotychczasowe kontrole i kopię oryginalnego stencil, gdy jest niezbędna.
- W przypadku pojedynczego WaveActiveBitOr rozdziel instrumentację
  oryginalnego drawu i kwalifikację split replay. Zależność pokrycia od
  wave sprawdzaj przez osiągalność discard i zależności SSA. Odróżnij
  poprzednio audytowaną klasę overlay 4RT od niezależnego dowodu.
  Wariant wave bez dowodu nie rozszerza uprawnień prywatnego replay.
  Nie dopuszczaj zewnętrznych zapisów, dodatkowych wave, wymuszonej
  wczesnej głębi i shaderów o niepotwierdzonej semantyce głębokości.
- Wcześniejsza kwalifikacja legacy nie blokuje nowej inspekcji przy
  zgodnym rzeczywistym PSO i odmowie starego filtra stanu. Nie zastępuj
  odmów UAV, blendingu, zmienionego bytecode, błędów geometrii ani budżetów.
  Zachowuj rozdzielne wyniki ID i replay. Katalog offline nie jest
  dowodem runtime ani listą hashy wymaganą przez nową kwalifikację.
- W masce `shader_features` diagnostyki przygotowania PSO bity 128, 256
  i 512 rozszerzają dotychczasowe bity bez zmiany rozmiarów struktur.
  Kolektor i host używają wspólnej definicji znanej maski flag.

## Diagnostyka właścicieli DepthPrepass i ponawianie pustego ID — 0.36.33

- Host cvdc.72, mask API17, JSON66. Sufiksy API właściciela DepthPrepass
  oraz dowodu replay DepthPrepass zachowują poprzednie kontrakty.
- Pusty ID z kompletnym snapshotem, ale niestabilnym rejestrem, może
  otrzymać nową próbę w tym samym budżecie dwóch finalnych ponowień i
  dotychczasowym terminie wyboru klatki. Wymagaj prawidłowej niezależnej
  obserwacji pustego wyniku i owner callback. Nie zmieniaj kryteriów
  akceptacji. Zapisuj liczniki zmian rejestru na obu końcach okna.
- Diagnostyczny tag właściciela DepthPrepass pochodzi z oryginalnego
  niepustego PS discard przy ścisłym stanie PSO, obserwowanym VRS,
  faktycznym D32S8 oraz potwierdzonym grafie i oryginalnym draw.
  Używaj osobnego bufora, markerów GPU i budżetów. Przywracaj dokładny
  OM, PSO i slot IA. Nie zastępuj PS i nie przełączaj VRS. Brak dowodu,
  konflikt grafu lub DSV blokują użycie obrazu. Zapisz częściowe pokrycie.
- Osobny bufor 4 B na wpis sparse pozwala potwierdzić bitowo równą
  dodatnią D32 z prywatnego oryginalnego przebiegu DepthPrepass. Nie
  zmniejszaj podstawowej puli 128 MiB ani nie mieszaj dowodu z materiałem.
  Dowód wymaga zachowania oryginalnego rate, zgodnej etykiety klasycznego
  replay i braku niejednoznaczności. Porównanie z surowym tagiem ujawnia
  różnice Z z coarse rasteryzacji, bez zakładania przyczyny wszystkich
  rozbieżności. Nie promuj go automatycznie do maski ID materiału.
- Obrazy nowej diagnostyki mają niższy priorytet niż już istniejące
  obrazy i maski, są rozliczane w limitach i sprzątaniu atomowego zapisu.
  Nowe dowody wymagają testu w grze po sprawdzeniu poza grą.

## Uzupełnianie maski ID potwierdzoną powierzchnią NPC — 0.36.34

- Użytkownik wprost dopuścił uzupełnianie masek ID natywnie i po DLSS
  dowodem właściciela powierzchni. Jest to rozszerzenie dotychczasowej
  definicji ID, z zachowaniem odrębnej diagnostyki pokrycia materiałem.
  Host cvdc.73, mask API18, JSON67. Dostępny tag materiałowy pozostaje
  pierwszym źródłem ID, a material recovery ma pierwszeństwo przed
  DepthPrepass. Zachowuj wszystkie dotychczasowe filtry i budżety.
- Przy poprawnie odczytanej głównej masce ID uzupełniaj wyłącznie
  surowy zero/clear. Wymagaj dodatniej, nieambiguous etykiety klasycznego
  replay, oryginalnego tagu właściciela DepthPrepass oraz tej samej
  etykiety w niezależnym dowodzie dokładnej dodatniej głębi. Wszystkie
  dowody muszą pochodzić z tej samej klatki/grafu i zasobu D32. Nie
  wymagaj równości coarse raster Z z fine-pixel D32, kiedy dokładny
  prywatny replay potwierdza D32, ale wymagaj prawidłowych dodatnich
  wartości obu głębokości. Nie uzupełniaj tła z rzeczywistym zapisem,
  unknown, konfliktu etykiet ani odrzuconych pozytywnych tagów. Brak
  całej głównej maski nadal podlega dotychczasowej polityce.
- Przenoś wyłącznie końcową maskę natywną istniejącym point-load po
  DLSS. Wymagaj zgodnej głębi obu obrazów i nie interpoluj etykiet.
  Raportuj liczbę odzyskanych pikseli natywnie oraz zaakceptowanych
  i odrzuconych po DLSS z podziałem na NPC. Nie deklaruj dokładności
  temporalnej rekonstrukcji.
- Uruchamiaj dowód końcowy dla każdej wybranej maski ID, również bez
  Mask and draw-owner details. Wewnętrzne obrazy przetwarzania nie
  wymuszają ich zapisu na dysk. Opcjonalne pliki zachowują istniejące
  kontrole i niższy priorytet. Brak dowodu pozostawia jawny ubytek.
- Prewarm bit 4 dotyczy DepthPrepass i jest włączany tylko przy wybranym
  ID. Przygotowuj warianty pasywnie, asynchronicznie i w osobnym cache,
  z pierwszeństwem dotychczasowych zadań oraz żądań rzeczywistej klatki.

## Kompozycja materiałów transparent — 0.36.35

- Host cvdc.74, mask API19, transparent mask API1, JSON68. Właściwa
  kompozycja jest włączona dla końcowego capture z danymi NPC, niezależnie
  od przełącznika diagnostyki. Zachowuj oryginalne obrazy i porównania
  pokrycia opaque, ich gorące ścieżki i warunki odrzucania.
- Dopuszczone klasy shaderów wynikają z rzeczywistej inspekcji DXIL/PSO.
  Dual-source nie może otrzymać dodatkowego celu koloru. Prywatny zero-RT
  D32S8 zachowuje VS/PS, discard, pełen zakres drawu i raster. Nie powtarzaj
  niebezpiecznego distortion, UAV ani wymuszonej wczesnej głębi.
- Pełnoobrazowe dowody wymagają audytowanego natywnego bindu D32 i RTV0,
  ich rzeczywistych stanów, kopiowanych przy bindzie deskryptorów OM
  (także null RTV1), dokładnego batch generation i owner generation
  oraz tożsamości komponentu/proxy przed draw i w callbacku. Nie stosuj
  surowego przeciążenia stateRead do typowanego offsetu zero. Źródłowy
  D32 pozostaje w DEPTH_READ|NPSR, przywracaj dokładny stan RTV0 i wszystkie
  znane korzenie, sterty i tabele. Fence frame+1 oraz markery są obowiązkowe.
- Rejestr pełnego typu-1 łańcucha rozróżnia potencjalne zapisy przed i po
  native copy, nawet gdy CPU nagrywa listy w innej kolejności. Utrata
  dowodu kolejności, możliwy UAV i późniejszy niezweryfikowany zapis
  blokują promocję. Znany scissor ogranicza wyłącznie obszar możliwego
  późniejszego zapisu RTV, bez pozytywnego użycia jako maski.
- Widoczne szkło może mieć zerową zmianę RGB. Pozostały transparent
  przyjmuj jedynie z faktyczną skończoną zmianą RGB i zgodną końcową barwą.
  Frag depth musi przejść rzeczywisty GE i bitowo zgodną dodatnią scenę
  native. Różnych przezroczystych właścicieli oznaczaj jako niepewność,
  także gdy pojedynczy dowód nie pozwala na promocję. Zachowuj bazowy
  dowód i filtry mechanicznych NPC. Post DLSS zachowuje point-load oraz
  kontrolę depth, bez deklaracji rekonstrukcji temporalnej RGB.
- Limit 20 slotów i 1 GiB obejmuje odrębną pamięć committed GPU/readback
  i sterty. Nie przekraczaj dotychczasowych limitów CPU/readback kolektora.
  Zwalniaj zasoby przez retire. Braki widoczności i budżetu jawnie zapisuj
  w JSON68. Testy GPU poza grą nie potwierdzają pełnej dostępności dowodu
  w grafie rozgrywki.

## Dokładne stany transparent i dowody kompozycji — 0.36.36

- Host cvdc.75, mask API20, JSON69. API19 pozostaje dostępne. W nagraniu
  0.36.35 wszystkie 1371 prób odrzucono. Nowy tor korzysta z audytowanego
  natywnego trackera wyłącznie przy rzeczywistym braku lokalnego wpisu
  stanu pojedynczego subresource. Nie zastępuj konfliktu, nieznanej
  mapy, aliasu lub split barrier. RTV0 musi mieć dokładny RENDER_TARGET,
  D32 DEPTH_READ|NPSR z opcjonalnym PSR. Oryginalny lokalny certyfikat
  weryfikuj ponownie po draw, a natywny certyfikat wymaga tej samej
  generacji, pierwszego i bieżącego stanu oraz potwierdzenia submission.
  Nie korzystaj z danych odrzuconych lub oczekujących dowodów także
  przy wykluczaniu potencjalnych późniejszych zapisów. Zamrażaj ocenę
  recording przed wykonaniem kolejki, uwzględniaj tylko już istniejące
  krawędzie i zachowuj dotychczasowe kontrole nakładających się wywołań.
- Non-dual-source dopuszcza wyłącznie dokładnie Target0 albo Target0+Target2
  przy dotychczasowej inspekcji DXIL, kontroli PSO, braku UAV i wczesnej
  głębi oraz zachowaniu discard. Szkło dual-source zachowuje oryginalne
  dwa wyjścia. Zero maski zapisu do RTV0 wyłącza wyłącznie obserwację
  konkretnego celu koloru, oddzielny potencjalny UAV pozostaje w rejestrze.
- Dołączaj dowód właściciela także bez Mask and draw-owner details.
  Rozliczaj oddzielnie przyczyny, budżety, kwalifikację po drawie i
  status końcowego slotu. Opcjonalne wiersze i obraz kompozycji są
  rozliczane w pamięci, limicie dyskowym i atomowym sprzątaniu. Obraz
  zawiera kandydata, potwierdzonego uczestnika i bazowe etykiety
  w pikselach uzupełnienia/konfliktu. Wartość nieznana i brak bazowego
  ID mają jawny status. Odróżniaj od niezależnego zrzutu surowych
  danych GPU dla każdego transparentnego slotu. Punktowy transfer po
  DLSS oraz dotychczasowy dowód głębi i filtr NPC pozostają obowiązujące.

## Zakres setter–draw transparent i kopia tagu depth — 0.36.37

- Host cvdc.76, mask API20, camera API12, JSON70. W `Transparents`
  rozdzielaj setter od właściwych drawów. Akceptuj wyłącznie ciągły
  zakres unikalnego SetRenderTargetsMain, unikalnych RenderElements
  oraz EndRenderTargetsMain w tej samej grupie, randze i przed native
  copy. Setter nie jest drawem. Freeze następuje w audytowanym OM;
  późniejszy draw wymaga tego samego settera, klatki/listy/generacji
  oraz żywego holdera i wszystkich wcześniejszych warunków.
- OnlyValidNow w ścieżce 2.5 wywołuje SetTag przed TransitionTexture.
  Dopuszczamy dodatkowy readback obok faktycznej pełnej kopii SDK,
  wyłącznie w zakresie TLS audytowanego SetTag i audytowanego
  CopyResource sl.common 2.14.1. Wymagaj rzeczywistego zasobu flow,
  zgodnych extentów, formatu R32, tej samej listy/generacji i jawnego
  lokalnego COPY_SOURCE bez nieznanej historii. Nie inferuj stanu z
  pola wrappera. Nie dodawaj barier ani zmian wiązań źródłowego depth.
  Marker frame/generation, fence, jednoznaczna akceptacja Tag i
  Evaluate oraz bitowe porównania producenta i tagu są obowiązkowe.
  Brak dowodu/duplikat/nakładanie się wywołań mają odrębny status.
