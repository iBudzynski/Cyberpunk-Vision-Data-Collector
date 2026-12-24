# Specyfikacja wykonawcza moda

Aktualne wydanie 0.36.37 używa hosta cvdc.76, mask API20, coverage API2,
renderer ID API5, owner raw API5, owner API2, skinning API14, camera API12 i schematu JSON70. Obowiązują najpóźniejsze
ustalenia w sekcjach dotyczących przechwytywania w zwykłej rozgrywce.

Kolektor 0.35.0 używa hosta cvdc.40, mask API7, skinning API10, camera API10
i schematu JSON41. Katalog cache dopuszcza 3211 dokładnych par VS/PS z
potwierdzeniem SHA-256 obu kontenerów, w tym 3068 nowych względem 0.34.2.
W opcji **Mask and draw-owner details** JSON41 dodaje odtworzone zakresy,
flagę ucięcia ich listy i liczniki wszystkich raportowanych powodów
pominięcia. Pokrycie czeka na odbiór w grze.
Bazową obsługę menu, serii i limitu opisują sekcje 2, 3, 7 i 8.
Bazowe dowody GPU i rozdzielenie domen głębi pochodzą z 0.32.0.
[Odbiór 0.32.0 w scenach z optyką](redgraph-integration.md#odbiór-runtime-0320--optyka-2026-11-23-0123)

Aktualny kontrakt określa sekcja [Konfigurowalny zapis i zakres przechwycenia](#konfigurowalny-zapis-i-zakres-przechwycenia).
W zakresie wyboru plików, skrótu F9 i warunkowego wykonania etapów zastępuje opis 0.33.x.

Historyczny status: build 0.16.0 dodaje częściowe mapowanie szkieletów, np. 27 z 71
kości, z jawnym null/status dla braków i nakładką tylko dostępnych połączeń
(sekcja 43). Pełny stos pozostaje zapisany. Host cvdc.11 / mask API 6, JSON18.
Synchronizacja konsumpcji pozy przez renderer pozostaje niezweryfikowana.
Wyniki poprzednich prób 0.15.0, w tym ruch, opisano w sekcjach 41–42.
Próba 0.16.0 z 12:55–12:56 potwierdziła osiem częściowych mapowań 27/71
z jawnymi 44 brakami (sekcja 46); dokładna synchronizacja pozostaje otwarta.

Pierwotna specyfikacja PoC 1.0 pozostaje lokalnym materiałem źródłowym.
Bieżące ustalenia opisuje ten dokument. Zasady pracy agentów określa
[AGENTS.md](../AGENTS.md).

## 1. Cel i zakres

- Pierwsza publikacja ma dotyczyć metody pozyskiwania i walidacji danych.
- Obecny zakres obejmuje wyłącznie mod do Cyberpunk 2077 2.5 podczas zwykłej
  rozgrywki. Aplikacja Python pozostaje na później. Nie badamy Photo Mode.
- PoC będzie sprawdzany na komputerze użytkownika. Odczytano GPU NVIDIA GeForce
  RTX 4070 Ti z około 12 GB VRAM; CPU i RAM nie zostały jeszcze ustalone.
- Z dokumentu źródłowego zachowujemy zakres surowych danych: RGB, kamera oraz
  dostępne informacje o wielu humanoidalnych NPC, ich komponentach, rigach
  i transformacjach. PoC obejmuje także zbieranie takich przechwyceń w sesji
  automatycznych zrzutów. Eksport gotowych etykiet pozostaje poza PoC.
  Depth i instance segmentation pozostają badawcze.
- Docelowo zbieramy dane podczas ruchu, bez zatrzymywania symulacji.
  Chwilowe zatrzymanie jest dopuszczone do diagnostyki w PoC.

## 2. Wyzwalanie i obsługa żądań

- Kolektor obsługuje w C++ cztery konfigurowalne skróty klawiaturowe. Domyślne
  przypisania to F8 dla zwykłego zrzutu, F9 dla diagnostycznego, F10 dla startu
  i zatrzymania serii oraz F11 dla anulowania bieżącej próby. Reaguje raz na
  naciśnięcie w aktywnym oknie gry, po zwolnieniu
  klawisza przy powrocie do okna. Przypisanie klawisza w menu nie wyzwala zrzutu.
- Wszystkie żądania korzystają z jednego workera. Gdy trwa przechwycenie lub
  zapis, kolejne ręczne żądanie otrzymuje komunikat o zajętości. Automatyczny
  termin przepada. W obu przypadkach kolejka pozostaje pusta.
- Skrót zgłasza żądanie. Kolektor może wybrać późniejszą klatkę, jeżeli spełnia
  warunki wspólnej klatki, widoku i dowodów GPU.
- Początkowy limit na znalezienie zsynchronizowanej klatki wynosi 5 sekund
  od przyjęcia żądania, obejmując próbę widoczności i obserwację pozy. Oczekiwanie
  na fence i markery docelowej klatki ma osobny limit. Zapis plików jest osobną
  fazą. Czasy poszczególnych faz mierzymy w grze.
- Anulowanie kończy bieżącą próbę. Przed publikacją zatrzymujemy zapis na
  bezpiecznej granicy operacji i sprzątamy rozpoznany katalog roboczy. Po
  atomowej publikacji zapis jest ukończony. Anulowanie i timeout korzystają
  z dotychczasowych reguł zwalniania zasobów GPU przez `retire`.

### Menu ustawień

- W menu głównym i menu pauzy **Mod Settings** udostępnia sekcję **Cyberpunk
  Vision Data Collector**. Zawiera ona skróty, interwał serii od 0 do 300 s
  i pole **Limit miejsca na zrzuty (GB)** od 1 do 5000 GB. Ustawienia stosujemy
  po zatwierdzeniu w menu, bez restartu gry.
- Mod Settings jest wymaganą zależnością kolektora dla gry 2.5. Wydanie 0.2.31
  wymaga RED4ext 1.31.0+, ArchiveXL 1.28.0+ i redscript 0.5.32+. Kolektor
  sprawdza zgodne API C++ podczas uruchamiania. Brak zgodnej integracji blokuje
  przechwytywanie i zapisuje jasną przyczynę w logu. Ustawienia przechowuje
  Mod Settings w swoim `user.ini`. Wyzwalanie skrótów i serii pozostaje w C++.
  [Wydanie dla 2.5](https://github.com/jackhumbert/mod_settings/releases/tag/v0.2.31) ·
  [API C++](https://github.com/jackhumbert/mod_settings/blob/main/include/ModSettings/ModSettings.hpp)
- W grze sprawdzamy zgodność ABI z przypiętym SDK, moment rejestracji ustawień
  i przekazanie wybranego klawisza do C++. Jeżeli pole przypisania klawisza
  wymaga mapowania akcji silnika, używamy listy obsługiwanych klawiszy.

### Sesja automatycznych zrzutów

- Po uruchomieniu gry seria jest wyłączona. Po włączeniu podczas rozgrywki
  pierwszy zwykły zrzut przypada od razu. Przy interwale 1–300 s kolejne
  przypadają w stałym rytmie. Domyślna wartość to 10 s. Interwał 0 zgłasza
  najwyżej jedną próbę na nową klatkę silnika, kiedy kolektor jest wolny.
  Próba nadal obejmuje wstępną widoczność, finalną klatkę i zapis. Przy
  zmianie interwału następny termin liczymy według nowej wartości.
- Pomijamy terminy, które przypadają podczas pracy workera, pauzy, otwartego
  menu, ładowania lub utraty fokusu gry. Po powrocie do rozgrywki seria czeka
  na kolejny termin. Pominięte zrzuty przepadają. Rozpoznanie stanów poza
  zwykłą rozgrywką wymaga potwierdzenia w grze 2.5.
- Zatrzymanie serii wstrzymuje nowe automatyczne żądania i pozwala dokończyć
  rozpoczęty zapis. Skrót anulowania dotyczy pojedynczej próby. Brak miejsca,
  przekroczenie limitu przez planowany zapis lub inny błąd uniemożliwiający
  dalszy zapis zatrzymuje serię i pokazuje przyczynę.

## 3. Synchronizacja i diagnostyka

- Oba tryby stosują te same kontrole techniczne przechwycenia, w tym kontrole
  klatki, widoku, fence, markerów, limitów i atomowej publikacji. Krytyczny błąd
  odrzuca próbę w obu trybach. Technicznie poprawny materiał może mieć braki
  anotacji, którym przypisujemy jawny status i przyczynę, zgodnie z podziałem
  odpowiedzialności opisanym w sekcji 55.
- Zwykłe przechwycenie zapisuje obie pary RGB/depth, maski, dostępne rigi i pozy
  oraz metadane dowodów. Diagnostyczne rozszerza pakiet o `camera_check.dds`,
  `pose_check.dds` i pełny eksport dziennika `ModifyDepth`, gdy są dostępne.
  JSON39 wskazuje `capture_mode` i `capture_source`. Niewyeksportowany dziennik
  ma jawny status `omitted_by_capture_mode`. Oba tryby
  działają podczas zwykłej rozgrywki. Stabilizacja sceny przez zatrzymanie
  symulacji pozostaje odrębnym zagadnieniem.

## 4. NPC i kompletność danych

- Obejmujemy również martwych i nieprzytomnych humanoidalnych NPC.
  Odczyt pozy wynikających z fizyki ragdoll wymaga osobnej weryfikacji.
- Dopuszczamy częściowe dane NPC. Zapisujemy dostępne informacje, a braki
  oznaczamy jawnie przy odpowiedniej encji lub komponencie, wraz z przyczyną.
- Kompletność danych i synchronizację oceniamy osobno. Brak danych dodatkowego
  rigu sam w sobie nie przekreśla poprawnego powiązania pozostałych danych
  z obrazem.
- Ten sam NPC zachowuje identyfikator przez czas życia encji w jednej sesji gry.
  Po usunięciu encji jej identyfikator nie jest ponownie używany.
- Nie gwarantujemy zachowania tożsamości po ponownym uruchomieniu gry
  ani wczytaniu zapisu.
- Każde przechwycenie zawiera własne dostępne definicje rigów potrzebne
  do interpretacji danych, w tym nazwy kości, hierarchię i transformacje
  referencyjne. Nie zależy od definicji z wcześniejszych przechwyceń.
- Wspólną definicję rigu zapisujemy tylko raz w obrębie danego przechwycenia.
  Niedostępne informacje pozostają jawnie oznaczone jako brakujące.

## 5. Obraz i początkowy profil graficzny

- RGB nie zawiera HUD-u gry, nakładek debugowych ani komunikatów moda.
- Preferujemy PNG tworzone przez mod. Dopuszczamy bezstratny zapis surowej
  tekstury i późniejszą konwersję w Pythonie, jeśli pomiary wykażą korzyść
  wydajnościową. Format i parametry obrazu zapisujemy w metadanych.
- Od 0.2.1 użytkownik może pozostawić DLSS, generowanie klatek i motion blur
  włączone. Przechwycenie odbywa się przed upscalingiem i rozmyciem, w wewnętrznej
  rozdzielczości renderowania. Nie zmieniamy ustawień gry. Szczegóły w sekcji 19.
- Obraz końcowy po rekonstrukcji/rozmyciu oraz klatki generowane nie są zbierane
  w tym etapie. Zapisany kolor jest surowy, przed tonemappingiem.

## 6. Lokalizacja i identyfikacja przechwyceń

- Katalog jest wyznaczany automatycznie, bez konfigurowania ścieżki przez
  użytkownika: `%LOCALAPPDATA%\CyberpunkVisionDataCollector\captures\`.
- Od wersji 0.33.1 Mod Settings pokazuje pełną ścieżkę w nagłówku **Save folder**
  i opisie limitu miejsca. Tekst pochodzi z tego samego katalogu, którego używa
  zapis.
- Każde przechwycenie ma osobny podfolder.
- Nazwa folderu zawiera datę, czas i losowy identyfikator, np.
  `2026-11-05_18-42-10_a7c3e921`. Ta sama wartość jest `capture_id` w metadanych.
- Nie opieramy numeracji na wspólnym liczniku. Nowe przechwycenia nie mogą
  nadpisywać wcześniejszych danych.

## 7. Zapis i błędy

- Zachowujemy wyłącznie ukończone zapisy przechwyceń. Przy błędzie zapisu
  usuwamy pliki nieudanej próby.
- Pozostałości po awarii procesu usuwamy przy następnym uruchomieniu.
  Nie mogą być uznawane za ukończone przechwycenia.
- Bieżący zapis roboczy i usuwanie pozostałości opisuje sekcja 19.
  Nie zachowujemy niekompletnych przechwyceń jako danych badawczych.
- Nigdy automatycznie nie usuwamy wcześniejszych przechwyceń, aby zwolnić miejsce.
  Przy braku miejsca odrzucamy nowe przechwycenie i pokazujemy komunikat.
- Ukończenie zapisu plików jest odrębne od kompletności odczytu NPC:
  ukończony zapis może zawierać jawnie oznaczone braki danych opisane w sekcji 4.

### Limit miejsca na zrzuty

- Limit dotyczy sumy logicznych rozmiarów plików przechwyceń w katalogu `captures/`.
  Obowiązuje od pierwszego uruchomienia i domyślnie wynosi `50 GB`
  (`50 000 000 000` bajtów). Użytkownik może ustawić w menu od 1 do 5000 GB
  całkowitych, czyli maksymalnie 5 TB. Wliczamy
  wcześniejsze przechwycenia, rozpoznane pozostałości zapisów roboczych oraz
  wszystkie pliki nowej próby, w tym nagłówki DDS, JSON, rigi, opcjonalną
  diagnostykę i marker roboczy. Zapisaną wartość stosujemy także po restarcie.
- Przed utworzeniem katalogu roboczego ustalamy pełny koszt pakietu w bajtach
  i rezerwujemy go na czas zapisu. Dopuszczamy zapis, gdy zajęte miejsce i
  rezerwacja mieszczą się w limicie. Uprawnienie do zapisu rozliczamy wspólnie
  dla danego katalogu, także przy równoległych instancjach kolektora. Gdy kosztu
  lub zajętości nie da się ustalić, próba kończy się przed zapisem. Osobno
  zachowujemy sprawdzenie wolnego miejsca na woluminie z dotychczasowym zapasem.
- Jeżeli pakiet się nie mieści, odrzucamy go w całości. Obniżenie limitu poniżej
  już zajętego miejsca blokuje nowe zapisy i zachowuje istniejące dane.
  Zmianę limitu podczas zapisu stosujemy na bezpiecznej granicy operacji.
  Jeśli bieżący pakiet przestaje się mieścić, przerywamy go przed publikacją
  i sprzątamy rozpoznane pliki robocze. Użytkownik może zwiększyć limit lub
  samodzielnie przenieść dane poza katalog przechwyceń.
- Skonfigurowana wartość musi należeć do zakresu 1–5000 GB. Błąd odczytu
  lub walidacji ustawionego limitu blokuje zapis i jest
  zgłaszany użytkownikowi.
  Limit kontroluje zapis kolektora. Zmiany plików wykonane poza modem uwzględniamy
  przy ponownym pomiarze zajętości przed zapisem.
- W odbiorze sprawdzamy domyślne 50 GB przy pierwszym uruchomieniu, pakiet
  mieszczący się dokładnie w limicie i pakiet większy od pozostałego budżetu
  o jeden bajt. Sprawdzamy też uwzględnienie wcześniejszych zrzutów po restarcie,
  zachowanie plików po obniżeniu limitu i zatrzymanie serii z komunikatem, gdy
  kolejny pakiet się nie mieści.

## 8. Informacja zwrotna

- W grze wyświetlamy krótkie komunikaty o przechwytywaniu, zakończeniu zapisu
  i przyczynie niepowodzenia. Szczegóły techniczne trafiają do logu.
- Seria ma komunikat startu, dyskretny wskaźnik aktywności i podsumowanie po
  zatrzymaniu. Pominięty automatyczny termin nie wywołuje osobnego powiadomienia.
- Komunikaty i wskaźnik są widoczne w grze poza punktami zapisu RGB. W odbiorze
  sprawdzamy ich jednoczesną widoczność na ekranie i brak w obu zapisanych RGB.

## 9. Technologie i budowanie

- Podstawą PoC są RED4ext i REDGraph. RED4ext uruchamia nasz plugin i zapewnia
  integrację z silnikiem; REDGraph jest wybraną zależnością do integracji
  z renderowaniem, kamerą i zasobami obrazu.
- Przydatność konkretnych API i punktów przechwytywania wymaga sprawdzenia
  w docelowym buildzie gry. Wybór zależności nie stanowi dowodu synchronizacji.
- Główne środowisko użytkownika: Visual Studio. Kompilator: MSVC, Windows x64.
- CMake jest wspólnym opisem budowania dla Visual Studio i terminala.
- Konfigurację przechowujemy w `mod/CMakeLists.txt` oraz
  `mod/CMakePresets.json`. Głównym wejściem do Visual Studio jest wersjonowane
  solution `mod/CyberpunkVisionDataCollector.slnx` z projektami
  `mod/CyberpunkVisionDataCollector.vcxproj` i `mod/REDGraph.vcxproj`. Build, Rebuild i Clean wywołują
  CMake z generatorem Ninja Multi-Config i kompilatorem MSVC. Nie generujemy
  dodatkowego solution ani projektów `ALL_BUILD` i `ZERO_CHECK`.
- Pliki wynikowe trafiają do ignorowanego `mod/build/`.
- WolvenKit może pomagać w analizie zasobów gry. Nie jest wybranym narzędziem
  do kompilacji naszego natywnego pluginu.

## 10. Podział kodu

Przyjęty początkowy podział w `mod/src/`:

| Plik | Odpowiedzialność |
| --- | --- |
| `plugin.cpp` | Uruchomienie i zamknięcie pluginu, rejestracja integracji. |
| `capture.cpp` | Żądanie, limit czasu, synchronizacja i przebieg przechwycenia. |
| `game_collector.cpp` | NPC, identyfikatory, komponenty, rigi i próbki pozy. |
| `render_collector.cpp` | Integracja z REDGraph i dotychczasowa diagnostyka kamery. |
| `frame_readback.cpp` | Bufory D3D12, kopie RGB/depth, fence i przekazanie danych CPU. |

W zaakceptowanym podziale 0.2.0 zapis plików i sprzątanie należą do
`capture.cpp`; nie tworzymy wcześniej proponowanego `capture_writer.cpp`.

Nagłówki o tych samych nazwach z rozszerzeniem `.hpp` dodajemy tam, gdzie
potrzebne są deklaracje współdzielone między plikami. Dokładne położenie
nagłówków oraz interfejsy pozostają do ustalenia.

Podział nie wymaga tworzenia klas. Zaczynamy od funkcji i prostych struktur.
Klasy stosujemy, gdy rzeczywiście porządkują stan, zasoby lub odpowiedzialności.
Logiczne sekcje i kluczowe miejsca kodu opisujemy sensownymi komentarzami,
zgodnie z `AGENTS.md`. Na tym etapie nie tworzymy plików implementacji na zapas.

## 11. Wspólny build i instalacja — 0.16.0

Otwórz mod/CyberpunkVisionDataCollector.slnx w Visual Studio. Solucja zawiera
projekty kolektora i REDGraph. Wybierz Release | x64 i zbuduj solucję.
CMake/Ninja pozostaje jedyną konfiguracją kompilacji; projekty VS przekazują
mu budowanie, a zależność projektów zapewnia kolejność bez równoległych
konfiguracji tego samego katalogu. Debug buduje oba DLL; Release także ZIP.

Z Developer PowerShell x64, w katalogu mod:

```powershell
cmake --preset windows-x64
cmake --build --preset debug
cmake --build --preset release
```

Źródła hosta: mod/third_party/REDGraph, baza 0.6.0, commit
29b7799e434101d5d6341eec4a609093bdd76e2a. UPSTREAM.json jest manifestem wersji
używanym przez build; SDK jest również przypięty. Nie pobieramy drugiego REDGraph.
Przykłady i samodzielne pluginy testowe upstream są wyłączone.

Paczka: mod/build/windows-x64/bin/CyberpunkVisionDataCollector-0.16.0.zip.
Drzewo Release zawiera red4ext/plugins/CyberpunkVisionDataCollector i REDGraph.
Każdy katalog ma swój DLL i informacje licencyjne; host ma też UPSTREAM.json.
CPack tworzy ZIP automatycznie z jawnych reguł install. PDB, import libraries,
REDGraph.ini i CET UI nie są pakowane. Nie ma dodatkowej solucji w build/.

Instalacja przy wyłączonej grze: cały ZIP przez Vortex + Deploy albo wypakowanie
zawartości do katalogu Cyberpunka. Wymagany RED4ext instalujemy osobno.
Własny host zastępuje oficjalny REDGraph.dll w tym samym miejscu; konflikt
w Vortex rozstrzygamy na korzyść paczki kolektora. Nie uruchamiamy dwóch hostów.
Nie nadpisujemy istniejącego REDGraph.ini i nie usuwamy przechwyceń.

Kolektor wymaga tożsamości hosta zgodnej z manifestem i sprawdza ją przez osobny
wersjonowany eksport, bez zmiany upstream API v1. Niezgodność wyłącza capture
z błędem. W logu oczekujemy REDGraph build verified: 0.6.0+cvdc.9, a po F8
RGB/depth capture saved. Capture.json ma schemat 18 z obiektem redgraph,
commitem, rewizją, ABI, instance_owner_api_version=1 i mask_api_version=4. Maska instancji ma częściowe pokrycie materiałów (sekcja 32).

Pełna struktura plików, kontrakt wersji, wyniki weryfikacji i procedura aktualizacji
znajdują się w [redgraph-integration.md](redgraph-integration.md).

## 12. Test funkcjonalny wejścia F8

### Zakres i wykonanie

Pierwszy zakończony test sprawdzał natywny skrót F8 i przekazanie żądania
do `cvdc::RequestDiagnostic` w `mod/src/capture.cpp`, z unikalnym ID w logu.
Deklaracja znajduje się w `mod/src/capture.hpp`. Obsługa wejścia pozostaje
w bieżącej wersji, natomiast funkcja żądania uruchamia teraz diagnostykę kamery i bounds
opisaną w sekcji 14. Nie utrzymujemy osobnej implementacji starego testu.

`plugin.cpp` rejestruje callback stanu `Running` przez API RED4ext.
W jego aktualizacji odczytujemy stan F8 przez Windows `GetAsyncKeyState`,
bez dodatkowego wątku i własnego hooka wejścia. Obsługujemy przejście klawisza
ze stanu puszczonego do wciśniętego; przytrzymanie nie powtarza żądania.
Po utracie aktywności okna wymagane jest puszczenie klawisza przed kolejnym
żądaniem. Nie odczytujemy klawisza dla innego procesu na pierwszym planie.
Po zamknięciu pluginu jego ścieżka obsługi wejścia jest wyłączona.

Nie sprawdzamy jeszcze, czy świat gry jest wczytany; `Running` jest stanem
aplikacji, a nie dowodem aktywnej rozgrywki. Test może reagować również w menu.
Skrót jest próbkowany przy aktualizacjach gry i nie blokuje obsługi F8 przez
grę ani inne mody. F8 jest na tym etapie stałą testową; konfiguracja docelowych
skrótów pozostaje do ustalenia.

Identyfikator testowego żądania ma postać
`YYYY-MM-DD_HH-MM-SS_<pełny GUID bez nawiasów>`. Używamy lokalnego czasu Windows
oraz `CoCreateGuid`; nie skracamy GUID-u. Docelowy kontrakt przechwycenia
nadal wymaga doprecyzowania. Błąd generowania ID jest raportowany w logu,
bez zgłaszania przyjęcia żądania.

CMake kompiluje `plugin.cpp`, `capture.cpp`, `game_collector.cpp`
oraz `render_collector.cpp`.
Dołączone `user32` i `ole32`
są standardowymi bibliotekami Windows SDK, nie osobnymi pakietami do pobrania.
Wciąż nie ma przechwytywania, korelacji klatek, limitu 5 sekund ani komunikatów
ekranowych; diagnostyka zapisuje wyniki tylko do logu.

### Wynik zakończonego testu wejścia

Wynik testu w grze: użytkownik potwierdził załadowanie pluginu, gotowość
obsługi F8 i wpis żądania z unikalnym ID. Przekazane logi z 5 listopada 2026
zawierają przyjęcie żądania o 21:35:12. Użytkownik potwierdził także poprawne
zachowanie przy przytrzymaniu F8 i przełączaniu do innej aplikacji.
Test wejścia uznajemy za zakończony. Nie jest to walidacja przechwytywania
obrazu, danych NPC ani synchronizacji. Nie dodawano testów automatycznych.

## 13. Diagnostyka rejestru NPC i komponentów

### Zakres i pliki

Zakończony etap rozszerzał F8 o listę wykrytych NPC, ich identyfikatory
oraz nazwy i typy komponentów. `game_collector.cpp` i `game_collector.hpp`
zawierają funkcje inicjalizacji, zamknięcia i diagnostyki rejestru.
`plugin.cpp` podłącza i odłącza hooki; `capture.cpp` nadaje żądaniu ID
i wywołuje diagnostykę. Pliki są dodane jawnie do CMake i `.vcxproj`.
Nie dodano nowej zależności ani klas zarządzających kolektorem.

### Punkty integracji i zgodność

Obserwujemy funkcje `world::RuntimeEntityRegistry::RegisterEntity`
i `UnregisterEntity`. Ich hashe w bibliotece adresów wynoszą odpowiednio
`2840271332` oraz `3878623943`; rozpoznana sygnatura obu funkcji to
`void(registry*, ent::Entity*)`.
Źródła techniczne: [sygnatury w Codeware](https://github.com/psiberx/cp2077-codeware/blob/main/src/Red/RuntimeScene.hpp)
i [identyfikatory w bibliotece adresów](https://github.com/psiberx/cp2077-codeware/blob/main/src/Red/Addresses/Library.hpp).
Codeware nie jest zależnością uruchomieniową naszego moda.

Adresy rozwiązuje eksport `RED4ext_ResolveAddress` załadowanego loadera.
Sprawdzamy, czy oba adresy są różne i wskazują wykonywalną pamięć głównego
modułu gry. W razie braku resolvera, adresu lub możliwości podłączenia hooka
inicjalizacja kończy się błędem i wpisem do logu. Podłączone hooki wycofujemy
przy niepowodzeniu dalszej inicjalizacji. Każdy hook wywołuje funkcję oryginalną.

Ta kontrola nie dowodzi poprawności ABI ani kompletności pokrycia.
Zgodność z docelowym buildem jest ograniczona przez deklarację runtime 2.5
w pluginie; poprawność punktów obserwacji nadal trzeba potwierdzić w grze.

### Życie encji i diagnostyka

- Rejestr przechowuje słabe uchwyty SDK oraz własny, rosnący identyfikator.
  Adres pamięci służy tylko jako wewnętrzny klucz i nie jest identyfikatorem
  eksportowanym. Nie utrzymujemy NPC przy życiu po usunięciu go przez grę.
- Wyrejestrowanie oznacza wpis jako nieaktywny. Ponowna rejestracja tego samego
  żyjącego obiektu zachowuje ID; nowy obiekt otrzymuje nowy numer.
  Wygasłe wpisy są usuwane przy diagnostyce. Numery nie są ponownie używane.
- Hooki mogą pracować na wątkach silnika. Rejestr chroni mutex; hooki nie zapisują
  logów i nie odczytują komponentów. Błędy alokacji/obsługi rejestru ustawiają
  jawny znacznik `tracking_error`.
- Po F8 pozyskujemy tymczasowe silne uchwyty do aktywnych encji. Kandydatem NPC
  jest obiekt, którego typ skryptowy dziedziczy po `NPCPuppet`. Nie filtrujemy
  po zdrowiu; martwe i nieprzytomne NPC nie są celowo wykluczane.
- Sam typ `NPCPuppet` nie potwierdza humanoidalnej budowy; docelowa
  klasyfikacja pozostaje otwarta.
- Nazwy, właściciela, status encji i tablicę komponentów odczytujemy według
  przypiętego SDK. Odrzucamy niewłaściwy status encji, nieprawidłowe rozmiary
  tablicy, puste uchwyty i rozbieżność właściciela. Limit 4096 komponentów
  jest zabezpieczeniem odczytu, nie docelowym limitem datasetu.
- Pozyskanie uchwytów komponentów blokuje naszą obsługę wyrejestrowania.
  Nie jest to blokada wszystkich modyfikacji komponentów przez silnik.
  Diagnostyka nie jest atomowym snapshotem ani dowodem synchronizacji.
- Na tym etapie lista obejmuje wykryte, załadowane encje, bez filtru frustum.
  Nie obejmuje automatycznie wszystkich reprezentacji dalekiego tłumu.

Pełne wypisywanie komponentów zastąpiono podsumowaniem bounds w sekcji 14.
Wyniki wcześniejszego testu zachowujemy jako zapis wykonanej weryfikacji.

### Wynik pierwszego testu rejestru w grze

Przesłany przez użytkownika log z 5 listopada 2026 zawiera jedno kompletne
żądanie diagnostyczne z godziny 23:41:01. Hooki zostały podłączone,
a diagnostyka odnotowała:

| Obserwacja | Wynik |
| --- | --- |
| Wywołania rejestracji / wyrejestrowania | 1182 / 70 |
| Aktywne śledzone encje wszystkich typów | 1112 |
| Unikalne identyfikatory kandydatów NPC | 142 |
| Zadeklarowane / wypisane komponenty | 18923 / 18923 |
| Komponenty typu `entAnimatedComponent` | 501 |
| Komponenty nazwane `root` / `deformations` / `face_rig` | 142 / 142 / 140 |
| Komponenty typu `gameHumanoidBody` | 142 |
| `tracking_error` / wpisy błędów | false / 0 |

Liczby pochodzą z pełnej analizy przekazanego logu. Od początku do końca
diagnostyki upłynęło 87 ms według znaczników logowania; nie jest to niezależny
pomiar całego narzutu ani opóźnienia renderowania.

Wynik potwierdza działanie obserwacji rejestru i odczytu nazw oraz typów
komponentów w tej próbie. Jedno żądanie nie dowodzi stabilności ID pomiędzy
przechwyceniami, poprawności wszystkich przypadków usuwania encji, kompletności
pokrycia tłumu ani synchronizacji z obrazem. Liczba 142 dotyczy kandydatów
z załadowanej sceny, bez filtrowania kadru. Obecność komponentu animowanego
nie potwierdza jeszcze odczytu definicji rigu ani bieżącej pozy kości.

## 14. Diagnostyka kamery i referencyjnych bounds

### Zakres i pliki

F8 nadaje żądaniu ID, odczytuje diagnostykę kamery, a następnie podsumowuje
bounds wszystkich kandydatów NPC i tworzy listę po filtrze kadru.
Pomijamy wyłącznie wynik `outside`; braki danych i przypadki niepewne zachowujemy.
Nie sprawdzamy zasłonięcia ani nie wypisujemy wszystkich komponentów.
Nie odczytujemy rigów, kości ani RGB i nie zapisujemy Capture Bundle.

- `render_collector.cpp/.hpp` — API REDGraph, kopia kamery dla żądania i projekcja narożników.
- `game_collector.cpp/.hpp` — rejestr, klasyfikacja bounds i wynikowa lista NPC po filtrze.
- `capture.cpp/.hpp` — wywołanie kolektorów po nadaniu ID i przyjęcie listy po filtrze.
- `plugin.cpp` — inicjalizacja i zamknięcie integracji.
- `CMakeLists.txt` i `.vcxproj` — zależność API i jawna lista plików w solution.

### Kamera

Rejestrujemy blok `CRenderInterface::CalculateSharedConstants` przez API
REDGraph. Obsługujemy również sytuację, gdy host ładuje się po naszym pluginie.
Odczytujemy kopię ostatniego zapisu cb12 pod blokadą hosta. Wymagamy 2512 bajtów
według układu dla gry 2.5 i niezerowego licznika zapisów.

Kandydatami macierzy są wiersze float4 o indeksach liczonych od zera:
1–4 (world-to-view), 9–12 (view-to-world), 13–16 (view-to-clip), według
[opisu REDGraph](https://github.com/dimkatet/REDGraph/blob/29b7799e434101d5d6341eec4a609093bdd76e2a/docs/internals.md).
Logujemy macierze, kandydacką pozycję kamery, surowy wiersz 0, licznik zapisów,
jego zmianę od poprzedniej próby oraz wynik kontroli macierzy odwrotnej.
`layout_check=consistent` jest kontrolą spójności proponowanego układu,
nie dowodem odczytu głównego widoku. Wartości niefinitywne lub inny rozmiar
bloku kończą diagnostykę kamery jawnym błędem.

API nie dostarcza tu identyfikatora klatki, viewportu ani gwarancji głównego
widoku. Log jawnie oznacza te braki. Nie deklarujemy synchronizacji z NPC.
Brak zgodnego REDGraph nie blokuje diagnostyki bounds; kamera zgłasza błąd.

### Bounds

Dla wszystkich kandydatów sprawdzamy istniejące, włączone komponenty
`entSkinnedMeshComponent` i ich już załadowane `meshHandle`. Nie wywołujemy
ładowania zasobów. Odczytujemy `CMesh.boundingBox` w lokalnej przestrzeni siatki.
Kontrola sprawdza skończoność współrzędnych, kolejność min/max i niezerowy rozmiar.

Są to ramki referencyjne zasobów, bez deformacji bieżącą pozą. Nie przedstawiamy
ich jako gotowych world bounds ani obrysu animowanej sylwetki. Nie łączymy ramek
z różnych przestrzeni lokalnych. Odczyt nie stanowi atomowego snapshotu silnika.

Log zawiera liczniki dla wszystkich kandydatów oraz najwyżej pięć przykładów
uporządkowanych po ID. Przykład pokazuje pierwszą prawidłową ramkę zasobu,
nazwę jej komponentu i jego pozycję światową; nie jest wynikiem wyboru NPC
widocznego na ekranie. Podsumowanie rozróżnia brak komponentów, brak zasobu,
nieprawidłowe ramki i wyłączone siatki. Podsumowanie bounds obejmuje wszystkich
kandydatów, a szczegółowe przykłady bounds dotyczą zachowanej listy.

### Diagnostyczna projekcja do kadru

Każde żądanie przekazuje tę samą kopię macierzy kamery do diagnostyki wszystkich
NPC. Nie odczytujemy kamery ponownie dla kolejnych komponentów. Brak kamery lub
nieudana kontrola macierzy daje wynik niepewny, bez zastępowania jej starą próbką.

Osiem narożników każdej poprawnej ramki przekształcamy obrotem kwaternionowym
SDK i pozycją `worldTransform` komponentu, a następnie macierzami world-to-view
i view-to-clip. Wymagamy skończonej pozycji i kwaternionu o kwadracie normy
różniącym się od 1 najwyżej o 0,01. Jest to diagnostyczne rozmieszczenie sztywnej
ramki: nie uwzględnia skinningu, a dodatkowa skala renderowania jest niezweryfikowana.

Przy konwencji wektorów wierszowych badamy jednorodną objętość Direct3D:
`-w <= x,y <= w`, `0 <= z <= w`. Dopiero wszystkie narożniki poza tą samą
płaszczyzną oznaczają ramkę poza kadrem. Brak takiej płaszczyzny oznacza tylko
potencjalne przecięcie. Używamy tolerancji `1e-5 * max(1, abs(w))`; przy
przecięciu okolicy płaszczyzny bliskiej lub oka wynik jest niepewny, chyba że
inna wspólna płaszczyzna już dowodzi rozdzielenia. Nie dzielimy przez `w` przy oku
ani za nim. Nie wyznaczamy prostokąta dla ramki przecinającej tę okolicę.

Podsumowanie `Projection diagnostic end` dzieli wszystkich kandydatów na:

- `potentially_in_frame` — co najmniej jedna ramka potencjalnie przecina kadr;
- `outside` — wszystkie dostępne ramki są poza kadrem i nie stwierdzono braków;
- `uncertain` — pozostałe przypadki, w tym brak zasobu, transformacji lub kamery.

Suma trzech liczników odpowiada liczbie kandydatów NPC. To klasyfikacja geometrii
referencyjnej, nie dowód widoczności sylwetki. Nie sprawdzamy zasłonięcia.
Logujemy najwyżej dwa przykłady z każdej kategorii, oprócz dotychczasowych pięciu
przykładów bounds. Prostokąt przykładowego komponentu ma współrzędne ekranowe
znormalizowane: lewy górny róg `(0,0)`, prawy dolny `(1,1)`. Nie przycinamy go
do tych granic ani nie przeliczamy na piksele bez zweryfikowanego viewportu.
To prostokąt jednej ramki, nie suma ramek NPC. Przykłady klasyfikacji nadal
obejmują także odrzuconych, oznaczonych `retained=false`, na potrzeby kontroli.

### Filtr kadru i lista wynikowa NPC

`CollectNpcCandidates` w `game_collector.cpp/.hpp` zastępuje dotychczasowe
`LogNpcBoundsDiagnostics`. Funkcja zwraca listę `NpcCandidate`: ID, tymczasowy
silny uchwyt encji i wynik klasyfikacji. Wynik `outside` nie trafia do listy
ani dalszej diagnostyki szczegółowej. `potentially_in_frame` i `uncertain`
trafiają do niej zawsze, również przy braku listy komponentów, zasobu siatki,
bezpiecznej transformacji, ramki lub poprawnej kamery. Nie usuwamy encji
z gry ani rejestru; kolejna próba klasyfikuje je ponownie z zachowaniem ID.

`capture.cpp` otrzymuje wynik po filtrze. Uchwyty żyją tylko do zakończenia
obsługi żądania; nie utrzymujemy listy między przechwyceniami. Funkcja zwraca
`nullopt` przy błędzie całego zbierania, zamiast przedstawiać częściową listę
jako poprawny wynik. Poprawna pusta lista jest odróżniana od błędu.

W `Projection diagnostic end` obowiązują zależności:

- `npc_candidates = potentially_in_frame + outside + uncertain`;
- `retained_npcs = potentially_in_frame + uncertain`;
- `rejected_npcs = outside` i `uncertain_retained = uncertain`.

`filter=frustum` oznacza włączoną regułę. Przy niepoprawnej lub niedostępnej
kamerze `filter_applied=false`: wszyscy kandydaci pozostają niepewni i zachowani,
a `rejected_npcs=0`. Brak nakładki nie wyłącza niezależnej klasyfikacji CPU.
Filtr wymaga odczytania referencyjnej geometrii wszystkich kandydatów; nie jest
jeszcze optymalizacją tego odczytu. Docelowe odczyty rigów/pozy nadal są odłożone.

### Nakładka diagnostyczna po F8

Po zakończeniu obliczeń F8 publikuje nieruchomy wynik projekcji na 3 sekundy.
Nie zatrzymuje gry ani nie śledzi ruchu NPC i kamery. Nowe F8 zastępuje poprzedni
wynik; także nieudana nowa próba usuwa poprzednią nakładkę. Po upływie czasu
mod przestaje żądać dodatkowego rysowania. Zamknięcie kolektora wyłącza tę ścieżkę.

Rysujemy po jednym prostokącie dla NPC z co najmniej jedną ramką potencjalnie
w kadrze. Jest to suma dostępnych projekcji jego komponentów w przestrzeni
ekranowej, przycięta do `[0,1]` na potrzeby rysowania. Ramki bez bezpiecznego
prostokąta, np. przecinające okolicę oka, nie wchodzą do tej sumy. Zielony kolor
oznacza dostępne ramki referencyjne, żółty — wynik częściowy. Żaden kolor nie
potwierdza widoczności, poprawności animowanej sylwetki ani synchronizacji z RGB.
NPC za ścianą także mogą dostać ramkę i pozostają na liście po filtrze kadru.
Zachowany NPC niepewny może nie mieć prostokąta, który da się bezpiecznie narysować;
liczba ramek nakładki nie musi więc odpowiadać liczbie zachowanych NPC.

Nakładka ma limit 120 prostokątów, zgodny z limitem 4096 bajtów bufora stałych
REDGraph. Przy przekroczeniu limitu log pokazuje `truncated`; kolejność wynika
z ID, nie odległości. Limit dotyczy tylko rysowania, bez zmiany liczników projekcji.
Log zawiera do pięciu ID i prostokątów nakładki, liczbę przygotowanych ramek,
pierwsze żądanie rysowania oraz liczniki zaakceptowanych i odrzuconych żądań
po upływie czasu. Akceptacja żądania nie jest dowodem obrazu wyświetlonego na GPU.

Implementacja zostaje w istniejących plikach kolektorów i `capture.cpp`.
Używamy draw companion REDGraph dla końcowego passa `CRenderNode_RenderFinal2D`:
silnik najpierw rysuje swój obraz, a host powtarza jego pełnoekranowy draw
z naszym pixel shaderem. Shader odrzuca piksele poza krawędziami ramek.
Zachowujemy vertex shader, render target, viewport i formaty silnika. GPU buforem,
deskryptorami i czasem życia sklonowanego PSO zarządza host; nie przechowujemy
wskaźników do tekstur klatek ani nie dodajemy własnego hooka Present.

Pixel shader `m_present` dla lokalnej instalacji 2.5 ma hash
`d168b35bae1bddd128bae1c9241213cd`; dane potwierdzono w `staticshader_final.cache`.
To inny hash niż przykład dla starszej gry w przypiętym SDK REDGraph. Oryginalny
shader odczytuje PS b0 i b6; nasz bufor dzierżawi b11, co host dodatkowo sprawdza
przy dopasowaniu PSO. Nakładka używa `TEXCOORD0` oryginalnego VS; jego zgodność
z projekcją sceny pozostaje do porównania w grze (`mapping=present_uv_unverified`).
Brak dopasowanego PSO, nieudany klon lub niedostępna dzierżawa daje jawny błąd
przy F8, bez próby rysowania na innym render target. Diagnostyka liczbowa nadal działa.

### Sprawdzenie przez użytkownika

1. Użyj RED4ext zgodnego z grą 2.5 oraz oficjalnego REDGraph 0.6.0,
   instalowanych osobno. Nasza paczka nie zawiera DLL hosta.
2. Zbuduj Release i przy zamkniętej grze podmień paczkę moda. Ręcznie utworzony
   ZIP nie odświeża się przy buildzie: ponownie spakuj folder `red4ext`.
3. W logu sprawdź `NPC registry hooks installed`, gotowość API REDGraph
   i `F8 camera/bounds diagnostic ready.`.
4. Wczytaj zapis z NPC i naciśnij F8. Sprawdź `Camera diagnostic`, wiersze
   macierzy, `NPC bounds sample` i `Bounds diagnostic end` lub jawny powód błędu.
5. Obróć kamerę i naciśnij F8 ponownie; następnie zmień pozycję gracza i powtórz.
   Porównaj macierze, kandydacką pozycję oraz licznik zapisów. Brak zmiany licznika
   albo `layout_check=failed` wymaga wyjaśnienia; niepoprawna kamera wyłącza
   odrzucanie NPC w tej próbie.
6. Porównaj `Projection diagnostic end` i `Projection sample` przed obrotem
   i po obróceniu kamery w stronę NPC oraz w przeciwną stronę. Sprawdź sumę
   kategorii, `retained_npcs=potentially_in_frame+uncertain`, `rejected_npcs=outside`
   i `uncertain_retained=uncertain`. `Diagnostic filtered result` musi podać
   tę samą liczbę zachowanych NPC. Nie wymagamy, aby liczba potencjalnych przecięć
   była równa liczbie widocznych postaci: ramki są referencyjne i brak testu zasłonięcia.
7. Przekaż te fragmenty logu. Liczba NPC nadal może znacznie przewyższać liczbę
   postaci na ekranie — filtr kadru nie sprawdza zasłonięcia.
8. Do sprawdzenia nakładki stań przed nieruchomym NPC, naciśnij F8 i przez
   3 sekundy nie poruszaj kamerą ani graczem. Porównaj położenie i rozmiar ramki
   z postacią; zrób zrzut ekranu podczas wyświetlania ramek. Powtórz po obrocie
   kamery, dopiero po ponownym F8. Poprzednia nakładka nie podąża za ruchem.
   Zrzut wykonujemy ręcznie — mod nie zapisuje jeszcze obrazu ani pliku PNG.
9. Sprawdź `Diagnostic overlay registered`, `Diagnostic overlay snapshot`,
   `Diagnostic overlay first draw` i `Diagnostic overlay expired` lub wpis
   `Diagnostic overlay unavailable`. Jeśli ramki nie pojawią się, przekaż te
   komunikaty oraz odpowiednie błędy z logu REDGraph.

6 listopada 2026 zbudowano Debug i Release przez główne solution Visual Studio
przy użyciu MSVC 19.51.36260.0. Obie kompilacje zakończyły się poprawnie.
Przesłane logi użytkownika z 6 listopada, 16:16:05 i 16:16:08, potwierdziły
połączenie REDGraph API 1 i odczyt bloku 2512 bajtów. Licznik wzrósł z 4592
do 4780; obie macierze przeszły kontrolę odwrotności z błędem około 0,000063
i 0,000132. Orientacja zmieniła się przy niemal stałej pozycji. Wszystkie 289
i 294 kandydatów miały ramki referencyjne. Nie dowodzi to synchronizacji z RGB.

Logi z trzech prób użytkownika z 22:20:00, 22:20:06 i 22:20:09 zawierały
odpowiednio 73/272/5, 76/268/5 i 71/271/5 kandydatów potencjalnie w kadrze,
poza kadrem i niepewnych. Sumy zgadzają się z liczbą kandydatów, kamera była
spójna, a `rejected_npcs=0`. Test nie rozstrzyga wizualnej zgodności ramek:
zmiany kierunku kamery były minimalne i nie sprawdzamy zasłonięcia.
Do wizualnej kontroli użyto następnie nakładki; wynik opisano poniżej.
Nakładkę i jej shader zbudowano 6 listopada 2026 przez główne solution w Debug
i Release, bez błędów kompilacji. Na tym etapie paczka Release zawierała DLL moda i dwie
licencje zależności. Nie uruchamiano tej wersji w grze po stronie agenta.
Nie dodano testów automatycznych.

W próbie użytkownika z 23:31–23:32 nakładka nie została uruchomiona:
`cbuffer=1 lease=-1 subscription=0`. Log zainstalowanego REDGraph wskazał wersję
0.5.1 i `lease_register: no companion #1`. Jest to brak obsługi dzierżawy
draw companion w tej wersji hosta, potwierdzony dokumentacją API (od 0.5.2).
Logi obu żądań nadal zawierały odczyt kamery i projekcję 7/122/7 kandydatów.
Ta próba wymagała aktualizacji REDGraph przed ponownym testem; nie jest to
potwierdzenie wizualnej poprawności ramek. Doprecyzowano wymagania i błąd rejestracji.

Po aktualizacji hosta log z 23:50:24 potwierdził rejestrację nakładki, 12 ramek,
221 zaakceptowanych żądań rysowania, brak odrzuconych żądań i zakończenie po
3 sekundach. Użytkownik potwierdził, że ramki otaczały widocznych NPC i były
również widoczne przez ścianę. To wstępna walidacja położenia projekcji, nie
kompletna walidacja animowanych bounds ani synchronizacji z obrazem.

Na tej podstawie uzgodniono włączenie filtra odrzucającego wyłącznie `outside`.
Lista po filtrze wymagała następnie sprawdzenia w grze. Dla wartości poprzedniego logu
133/12/115/6 oznaczałaby 18 zachowanych NPC i 115 odrzuconych; rzeczywiste liczby
mogą zmieniać się wraz ze sceną. Nie dodajemy odrębnego trybu starej implementacji
bez filtra. Nakładka diagnostyczna nadal pokazuje wynik F8 przez 3 sekundy.
Nową wersję z filtrem zbudowano w Debug i Release przez główne solution
Visual Studio. Kompilacja nie zastępuje testu listy wynikowej w grze;
nie dodano testów automatycznych.

Test użytkownika z 7 listopada, 00:00:19, potwierdził klasyfikację 135 kandydatów:
9 potencjalnie w kadrze, 119 poza nim i 7 niepewnych. Lista wynikowa zawierała
16 NPC; odrzucono 119, zachowano wszystkie 7 niepewnych. Przykładowe wpisy
`retained=false` dotyczyły `outside`, a `retained=true` obejmowały także brak
ramek i niekompletną geometrię. Nakładka przygotowała 9 ramek i przyjęła 237
żądań rysowania bez odrzuceń. To weryfikacja reguły filtra w jednej próbie.

## 15. Diagnostyka powiązania NPC z siatkami renderera

### Cel i pliki

Przed wykrywaniem zasłonięcia sprawdzamy, czy geometria renderera ma powiązanie
z konkretnym NPC. Częściowo widoczny NPC ma docelowo pozostać w wyniku; minimalny
próg widoczności ustalimy później. Brak powiązania geometrii nie jest dowodem
niewidoczności. Nie włączamy filtra zasłonięcia, nie odczytujemy jeszcze depth
ani maski ID i nie zmieniamy dotychczasowego filtra kadru lub nakładki.

Zmiany pozostają w `render_collector.cpp/.hpp`, `game_collector.cpp/.hpp`
i `capture.cpp`. Nie dodajemy zależności, plików ani folderów źródłowych.
`AcquireComponents` współdzieli dotychczasowe kontrole życia encji i rozmiaru
tablicy komponentów między diagnostyką bounds a diagnostyką powiązań.

### Obserwacja renderera i odczyt po F8

Podczas inicjalizacji REDGraph rejestrujemy `mesh_proxy_subscribe` dla wszystkich
siatek tworzonych przez komponenty. Callback zbiera wyłącznie metadane CREATED
i DESTROYED: uchwyt proxy, adres komponentu i encji jako klucze porównania,
hash zasobu, liczbę chunków z chwili utworzenia oraz znacznik skinned.
Nie dereferencjonuje obiektów gry, nie loguje i nie utrzymuje ich przy życiu.
Mapa jest chroniona mutexem, a błąd aktualizacji ustawia `tracking_error`.
Przy wyłączeniu kolektora callback przestaje zbierać dane, a mapa jest czyszczona.

Po F8 kopiujemy metadane, zwalniamy własny mutex i sprawdzamy uchwyty przez
`mesh_proxy_frame`. Nie trzymamy własnej blokady podczas wywołania hosta.
Błędy zapytań są liczone i taki rekord nie potwierdza żywego powiązania.
Nie jest to atomowy snapshot: proxy może zniknąć lub zmienić się po odczycie.
Przypisujemy rekord wyłącznie przez zgodność komponentu i właściciela; wspólny
hash zasobu nie wystarcza do utożsamienia siatek różnych NPC.

Diagnostyka obejmuje wynik filtra kadru, również zachowanych niepewnych NPC.
Dla każdego włączonego komponentu rozpoznanego przez RTTI rozróżniamy:

- `morph` — `entMorphTargetSkinnedMeshComponent`;
- `skinned` — `entSkinnedMeshComponent` i typy pochodne;
- `mesh` — `entMeshComponent` i typy pochodne.

Log nie przypisuje tym kategoriom automatycznie anatomii. Pokazuje najwyżej dwa
przykłady powiązanych komponentów każdego rodzaju oraz pięć podsumowań NPC.
Wszystkie wykryte niepowiązane komponenty wypisuje oddzielnie, zgodnie z opisem
poniżej; nie wypisuje pełnej listy pozostałych komponentów. Liczniki obejmują
całą zachowaną listę; komponent z kilkoma proxy jest liczony jako jeden powiązany komponent.

### Identyfikacja wszystkich wykrytych braków

Przed decydowaniem o znaczeniu brakujących siatek wypisujemy fakty o każdej
włączonej siatce bez potwierdzonego żywego powiązania w bieżącej próbie:

- `Unlinked mesh owner` — raz dla właściciela mającego braki: ID diagnostyczne,
  engine ID, klasa RTTI, nazwa appearance i hash szablonu encji oraz klasyfikacja kadru;
- `Unlinked mesh component` — każdy brak: ID właściciela, nazwa i rzeczywisty
  typ komponentu, kategoria morph/skinned/mesh, hash zasobu i nazwa mesh appearance.

Lista braków nie ma limitu próbkowania. `unlinked_logged` powinno równać się
`unlinked_components`; `owners_with_unlinked` podaje liczbę właścicieli z brakami.
Zakres nadal obejmuje zachowanych kandydatów i poprawnie odczytane, włączone
komponenty trzech rozpoznanych rodzajów. Niedostępnej tablicy komponentów nie
przedstawiamy jako kompletnej listy braków; jej brak jest osobno liczony.

Nie wyprowadzamy anatomii ani znaczenia siatki z samego typu morph. Nazwa
wyświetlana postaci pozostaje `display_name=unavailable`; appearance jest nazwą
techniczną wyglądu, nie zastępczą nazwą postaci. `player_class=true/false` sprawdza
wyłącznie dziedziczenie RTTI po `PlayerPuppet`, bez wywołań funkcji gry.
Nie potwierdza to tożsamości aktualnie sterowanego gracza (`player_identity=unverified`).
Hash zasobu jest odczytywany bezpośrednio z referencji w komponencie, bez ładowania
lub rozwiązywania zasobu. Pustych nazw i nieznanej roli nie zastępujemy domysłami.
Braki mogą wynikać również z ograniczenia API, limitu hosta lub zmian cyklu życia;
nie dowodzą braku siatki w rendererze ani jej niewidoczności.

### Ograniczenia i interpretacja

API REDGraph nie obejmuje wszystkich reprezentacji: głowy tworzone jako morph
targets i daleki tłum mogą pozostawać poza tą subskrypcją. Nie uznajemy nawet
powiązania wszystkich rozpoznanych komponentów za dowód kompletności sylwetki
(`head_coverage=unverified`). Host ma też limit śledzonych proxy; bez błędu
w naszym callbacku nadal może brakować zdarzeń po przekroczeniu limitu hosta
(`host_capacity_coverage=unverified`). W razie braków należy sprawdzić log REDGraph.

`collected_frame` i `collected_views` pokazują zebranie siatki przez renderer,
nie przejście jej pikseli przez test głębokości ani potwierdzenie głównego widoku.
Nie odrzucamy NPC na podstawie tych pól (`rejected_by_mesh_links=0`). Brak
gotowego API lub błąd tej diagnostyki nie zmienia wynikowej listy filtra kadru.

### Sprawdzenie w grze

1. Użyj oficjalnego REDGraph 0.6.0. Przy wyłączonej grze podmień paczkę kolektora z Release;
   jeśli korzystasz z Vortex, ponownie spakuj folder `red4ext`.
2. Sprawdź komunikat `Mesh-link diagnostic registered` lub jawny błąd API.
3. Wczytaj zapis z NPC i naciśnij F8. Powtórz po zmianie miejsca lub załadowaniu
   innego zapisu, aby sprawdzić, czy rejestr reaguje na tworzenie i usuwanie proxy.
4. Przekaż `Mesh-link diagnostic begin/end`, `Mesh-link NPC sample` oraz
   `Mesh-link component sample` wraz z towarzyszącymi rekordami `mesh_proxy`.
   Do identyfikacji braków potrzebujemy wszystkich `Unlinked mesh owner` oraz
   `Unlinked mesh component`. Sprawdź także `unlinked_logged=unlinked_components`.
5. Nakładka i filtr kadru mają nadal działać jak wcześniej. Liczba zachowanych
   NPC może przekraczać liczbę widocznych postaci, bo zasłonięcie nie jest badane.

Diagnostykę zbudowano 7 listopada 2026 w Debug i Release przez główne solution
Visual Studio, bez błędów kompilacji. Na tym etapie paczka zawierała DLL moda i dwie licencje.
Wynik wymaga sprawdzenia runtime przez użytkownika. Nie dodajemy testów
automatycznych ani nie traktujemy kompilacji jako potwierdzenia powiązań w grze.

W teście z 00:28:42, 00:28:50 i 00:28:55 powiązano odpowiednio 323/347,
159/181 i 283/305 rozpoznanych komponentów zachowanych NPC. Morph pozostawały
niepowiązane: 0/16, 0/14 i 0/14; nie wystąpiły błędy śledzenia ani zapytań o proxy.
Dotychczasowe próbki nie identyfikowały wszystkich braków i nie potwierdzały,
że są one głowami. Rozszerzenie logu służy ustaleniu ich roli przed rozszerzaniem
integracji renderera. Filtr kadru, nakładka i reguły zachowania NPC pozostają bez zmian.

## 16. Oficjalny REDGraph i dalszy kierunek

Decyzja historyczna; wymóg niemodyfikowanego hosta zastąpiono wspólnym buildem
opisanym w sekcji 11 i redgraph-integration.md.

REDGraph pozostaje zewnętrzną, niemodyfikowaną zależnością. Użytkownik odrzucił
utrzymywanie własnego buildu hosta; własne rozwiązania rozwijamy w `mod/`.
Usunięto eksperymentalny patch pojemności, skrypt nakładania, budowanie hosta,
jego pliki z paczki i wygenerowane artefakty tego wariantu. Przywrócono oryginalne
źródło zależności. Oficjalny REDGraph 0.6.0 jest instalowany osobno.

Potwierdzone przepełnienie 4096 proxy w logu o 01:42:53 pozostaje ograniczeniem
obecnej diagnostyki. Nasza subskrypcja obejmuje wszystkie siatki obsługiwane przez
API, nie tylko kandydatów po F8. Pominięte wpisy nie są uzupełniane po zwolnieniu
miejsca. Odczyt powiązań nie może więc służyć do automatycznego odrzucania NPC.
Zmniejszenie listy NPC po filtrze kadru nie usuwa wcześniej powstałych braków hosta.

Dotychczasowy filtr kadru, nakładka i diagnostyka powiązań pozostają w naszym
modzie. Nie wdrożono testu zasłonięcia, maski identyfikatorów ani nowej ścieżki
morph. Dalszy sposób badania widoczności uzgodniono w sekcji 17, bez założenia,
że globalny rejestr proxy REDGraph jest kompletny i bez modyfikacji hosta.

## 17. Zaakceptowany własny test widoczności GPU

### Sposób wykonania

Użytkownik zaakceptował osobny pass GPU tworzący maskę identyfikatorów NPC,
zaimplementowany w naszym modzie. Oficjalny REDGraph udostępnia urządzenie
i punkt wykonania passa; jego rejestr mesh proxy nie jest źródłem prawdy
o przynależności geometrii ani kompletności danych. Nie modyfikujemy hosta.

1. Obsługa żądania przekazuje kandydatów po obecnym filtrze kadru.
2. Własna integracja renderera przypisuje geometrię i instancje rysowania do
   konkretnego NPC; wspólny zasób siatki nie wystarcza do ustalenia właściciela.
3. Dla jednej klatki odtwarzamy geometrię kandydatów w osobnej masce ID,
   względem gotowej głębokości nieprzezroczystej sceny. Nie zapisujemy do
   głębokości silnika ani RGB. Wymagane są bieżąca deformacja, właściwy widok,
   viewport i zachowanie testów wycinania materiałów.
4. Po potwierdzonym zakończeniu pracy GPU odczytujemy liczby widocznych próbek
   poszczególnych ID. Wynik odnosi się do tej samej klatki co geometria i głębokość.

`visible` oznacza dodatnią liczbę potwierdzonych widocznych próbek. `occluded`
jest dopuszczalne dopiero po sprawdzeniu kompletnej wymaganej geometrii danej
klatki bez widocznych próbek. Brak przypisania, materiału, geometrii lub dowodu
synchronizacji oznacza `unknown`; taki NPC pozostaje zachowany. Minimalny próg
widoczności ustalimy później. Pierwszy zakres dotyczy bezpośredniej widoczności
względem nieprzezroczystych przeszkód; szkło, włosy, materiały wycinane i odbicia
wymagają odrębnej walidacji. Nie przybliżamy sylwetki samym bounding boxem.

### Pliki i zależności

Uzgodnione pliki to `mod/src/npc_visibility.cpp`, `mod/src/npc_visibility.hpp`
i `mod/shaders/npc_visibility.hlsl`. Powstaną wraz z rzeczywistą implementacją,
bez pustych modułów lub shadera na zapas. Istniejące kolektory i obsługa żądania
przekazują dane, CMake kompiluje shader przez DXC, a projekt VS pokazuje nowe
źródła. Własna ścieżka ma zastąpić obecną diagnostykę subskrybującą wszystkie
proxy, gdy faktycznie przejmie jej odpowiedzialność; nie usuwamy działającego
odczytu przed zapewnieniem następcy.

### Stan rozpoznania, przed implementacją

W źródłach i lokalnym EXE 2.5 znaleziono punkt rysowania partii siatek
`CRenderGeometryBatcher::DrawMeshInstances`, wywołujący `GpuApi::DrawIndexedPrimitive`.
To nie potwierdza jeszcze ABI całej integracji ani mapowania instancji do NPC.
Jedno wywołanie może obejmować wiele instancji. Nie wdrożono na tej podstawie
hooka, nie zgadujemy właścicieli przez podobną pozycję i nie uznajemy identycznego
zasobu za identyczną encję.

Dokumentacja grafu REDGraph dotyczy starszej wersji gry. Do wyboru konkretnego
zasobu głębokości i miejsca wykonania potrzebny jest zrzut grafu z docelowej
konfiguracji 2.5. Oficjalna opcja `[Diagnostics] RenderGraphDump = true` zapisuje
w `red4ext/plugins/REDGraph/render-graph/` listę węzłów, shaderów i zasobów
(`graph-NNN.txt`, `graph-NNN-shaders.txt`, `graph-NNN-resources.txt`). Włącza się
przy starcie gry; nie wymaga zmiany DLL. Użytkownik wczytuje scenę z NPC,
pozostaje w rozgrywce kilkanaście sekund i kończy grę przed przekazaniem plików.
Pozwala to dobrać zasób i pass; samo w sobie nie rozwiązuje przypisania instancji.

### Analiza przekazanego zrzutu grafu 2.5

Przeanalizowano 16 plików z instalacji użytkownika, z katalogu
`red4ext/plugins/REDGraph/render-graph/`. Nie kopiujemy zrzutów diagnostycznych
do repozytorium. `graph-000` zawiera 13 węzłów; `graph-001` ma 91, a
`graph-002` i `graph-003` po 90. Spisy shaderów dwóch ostatnich obejmują po
300 klatek. Dla `graph-003` rzeczywiste wykonanie potwierdza RT, bez Path Tracing.
Numery węzłów są lokalne dla zrzutu, nie stanowią stałych identyfikatorów API.

Potwierdzone żądania zasobów w `graph-002` i `graph-003`:

- `0x61f178d4` jest zapisywany przez `DepthPrepass`, etapy GBuffer i
  `Hair_Opaque`, a następnie przez `SetRenderTargetsMain` w
  `Skin_Post_and_Forward_Opaque`. To kandydat na głębokość geometrii sceny.
- `PostGBufferOverrides / CRenderNode_ModifyDepth` deklaruje odczyt
  `0x61f178d4` oraz zapis **innego** zasobu, `0xdebf0c27`. Drugi zasób jest
  później czytany m.in. przez SSS i mgłę. Oficjalny przykład REDGraph
  `selftest/flow_probe.cpp` używa `0xdebf0c27` jako głębokości z DSV tylko
  do odczytu; nie dowodzi to równoważności obu zasobów w naszym teście.
- Oba zasoby są deklarowane w `DeclareCommonResourceAllocs`. W zrzutach
  002/003 ich deskryptory mają rozmiar 1485 × 835; kody formatów silnika
  wynoszą odpowiednio `0x19` i `0x1b`. Nie są to wartości `DXGI_FORMAT`.
  Nie zakładamy rozdzielczości końcowego RGB ani spełnienia profilu natywnego.

Punktem do dalszej weryfikacji jest koniec grupy
`Skin_Post_and_Forward_Opaque`, przed `HologramDepth_and_Distortion` i
`Transparents`: uwzględnia późniejsze deklaracje zapisu głębokości, których
nie obejmuje sam koniec `DepthPrepass` ani GBuffer. Zrzut potwierdza zależność
grup 53 → 54 w grafach 002/003 oraz późniejszych konsumentów zasobu.
To wybór kandydata na punkt integracji, jeszcze nie dowód poprawnego widoku,
konwencji Z ani gotowej głębokości wszystkich elementów końcowego obrazu.
Istnieje także późniejszy `Forward_NoTXAA` z deklaracjami zapisu
`0x61f178d4`; zakres jego geometrii wymaga uwzględnienia przy walidacji.

Przed użyciem należy sprawdzić rzeczywisty `ID3D12Resource::GetDesc`, widok,
konwencję głębokości i działanie `ModifyDepth`; sama deklaracja zapisu nie
potwierdza, że w każdej klatce nastąpił zapis pikseli. Pass musi zadeklarować
odczyt w RenderFlow i korzystać z przejść stanów hosta. Wskaźnika zasobu nie
przenosimy między klatkami. Zrzut shaderów pokazuje PSO i etapy wykonania,
nie właścicieli instancji ani kompletność geometrii konkretnego NPC.
Nadal konieczne jest potwierdzenie przypisania instancji do NPC, bieżącej
deformacji i zachowania materiałów przed budową maski.

### Własne powiązanie rekordu geometrii z NPC — rozpoznanie statyczne

Analizę wykonano na lokalnym EXE 2.5, SHA-256
`D36E74C47592E9C656AE250078CB40B2BE63C782AF5BFBEFF2280D43E653FAB4`,
przez odczyt dezasemblacji `dumpbin`. Poniższe adresy to RVA tego pliku,
bez bazy modułu i bez gwarancji zgodności z inną aktualizacją gry. Nie są
gotowymi sygnaturami hooków. Źródła SDK i REDGraph czytano jako materiał
referencyjny; nie zmieniano zależności, EXE ani instalacji gry.

Odnaleziono ścieżkę opartą na tożsamości obiektu, niezależną od rejestru proxy
REDGraph:

1. W SDK komponenty `entSkinnedMeshComponent` i
   `entMorphTargetSkinnedMeshComponent` mają `SharedPtr<IRenderProxy>` pod
   offsetami odpowiednio `0x1e0` i `0x1e8`. To punkt powiązania komponentu
   należącego do NPC z konkretnym proxy, także dla morph. Nie oznacza jeszcze
   bezpiecznego odczytu tego pola przy równoczesnej zmianie wyglądu. Zwykły
   `entMeshComponent` nie ma w aktualnym nagłówku jawnego pola proxy.
2. `CollectElements` (`0x330320`) oraz `CollectChunkWithMaterial`
   (`0x3313bc`) pracują na konkretnym proxy. W drugiej funkcji ścieżka
   przy `0x331d47` odczytuje `proxy + 0x98`, a `0x331d5a` ogranicza indeks
   maską `0x3ffff` i umieszcza go w drugim słowie rekordu geometrii.
   Rekordy zapisywane do listy mają po 16 bajtów. To indeks renderera,
   nie identyfikator NPC ani dowód widoczności.
3. Kod obsługi rekordów w kilku niezależnych funkcjach odzyskuje proxy tak samo:
   `index = uint32(record.word1) & 0x3ffff`, następnie odczytuje pierwsze
   słowo wpisu pod `renderData + 0x270248 + 24 * index` i maskuje je przez
   `0x00ffffffffffffff`. Widać to m.in. przy `0x49bf58`, `0x49c38f`,
   `0x49cad5` i `0xc36128`. Odczytany wskaźnik trafia do funkcji operujących
   na transformacji i custom data proxy. Potwierdza to znaczenie wpisu;
   nie opieramy powiązania na podobieństwie pozycji lub zasobie siatki.
4. Pętla przygotowania rysowania przy `0x334fdc` odczytuje ten sam indeks,
   a przy `0x334fff` oblicza adres 24-bajtowego wpisu. Zapisuje go do
   `batch + 0x50`. Przy `0x335050` osobno dekoduje zakres transformacji
   instancji. Silnik zachowuje więc informację o właścicielu na etapie
   przetwarzania rekordu, przed końcowym wywołaniem GPU.

**Nie wolno przypisać całego końcowego draw do `batch + 0x50`.** Wpis ten
może zmieniać się podczas budowania partii. Funkcja `0x335544` odczytuje
liczbę instancji z bitów 18–32 drugiego słowa rekordu i dopisuje dane do
istniejących buforów partii (m.in. liczników `+0x0c` i `+0x1c`). Zwykła
ścieżka kopiuje transformacje po 48 bajtów. Istnieją osobne warianty oraz
rysowanie wykonywane przez `0x3335d8`; nie zakładamy jednego formatu wszystkich
instancji. Wspólna partia nie dowodzi wspólnego NPC.

Wniosek wykonawczy: własna integracja powinna rejestrować właściciela **każdego
dopisywanego zakresu instancji**, zanim rekord zostanie scalony z innymi.
Łańcuch ma postać: rekord geometrii → wpis renderera → konkretne proxy →
komponent → nasz identyfikator NPC. Własne metadane zakresów należy wiązać
z konkretną partią, klatką i widokiem, uwzględniając flush oraz zmianę bufora.
Sam `DrawIndexedInstanced` i publiczny callback draw REDGraph nie wystarczą
do odtworzenia wszystkich właścicieli już po scaleniu.

Przed wdrożeniem pozostają do potwierdzenia: pełne ABI wybranych punktów,
zasięg wariantów skinned/morph i zwykłych komponentów, spójny odczyt powiązań
komponent–proxy oraz czas życia wpisów. Mutex naszego rejestru NPC nie
synchronizuje wymiany `SharedPtr` przez silnik; samo SEH lub zwiększanie
refcount po niezabezpieczonym odczycie nie rozwiązuje tego problemu.
Indeks i surowy adres nie są trwałą tożsamością: ponowne użycie wpisu/proxy
musi unieważniać dawne powiązanie. Należy też sprawdzić współpracę punktów
integracji z detourami zainstalowanymi przez oficjalny REDGraph.

Rozpoznanie potwierdza rzeczywistą ścieżkę powiązania rekord–proxy w tym EXE,
ale nie stanowi jeszcze sprawdzonego w grze mapowania każdej instancji GPU.
Implementacja musi najpierw zweryfikować te powiązania i zakresy;
nie może na ich podstawie przedwcześnie odrzucać NPC ani deklarować gotowej
maski widoczności.

### Historyczny build 0.1.1 — obserwator usunięty w 0.2.0

Poniższy opis dokumentuje poprzedni eksperyment. Nie jest instrukcją testowania
bieżącego buildu. Źródła, rejestrację hooków i artefakty obserwatora zastąpiono
przechwytywaniem RGB/depth z sekcji 19.

Dodano `mod/src/npc_visibility.cpp` i `.hpp`, widoczne w projekcie VS i
kompilowane przez CMake. Mod instaluje własne detoury `0x3335d8` oraz
`0x335544`, po sprawdzeniu znacznika czasu PE, rozmiaru obrazu i pierwszych
20 bajtów obu funkcji. Niezgodność lub odmowa instalacji wyłącza obserwator,
z komunikatem w logu. Nie instaluje hooków kolekcji/proxy REDGraph i nie
modyfikuje jego źródeł ani DLL. Oryginalne funkcje gry są zawsze wywoływane.

Po F8 kandydaci dostarczają adresy komponentów i zaobserwowane adresy proxy
skinned/morph. Nie kopiujemy niezabezpieczonego `SharedPtr` i nie wykonujemy
AddRef na surowym wskaźniku. Przez trzy sekundy obserwator odczytuje bieżący
rekord oraz wpis wskazany przez `batch + 0x50`; sprawdza zgodność indeksu
rekordu z indeksem proxy. Liczy rekordy obu ścieżek i zakodowane liczby
instancji dla pasujących adresów. Nie przechowuje wskaźników buforów partii.
Odczyty pamięci w callbacku są osłonięte SEH, błędy C++ nie wychodzą do gry.
Brak wpisu nie jest dowodem zasłonięcia. Obserwacja nie ma limitu globalnej
liczby proxy hosta; mapa zawiera tylko adresy komponentów kandydatów.

To **obserwacja powiązań adresowych**, nie ukończone mapowanie instancji GPU:
adres komponentu/proxy może zostać ponownie użyty, a F8 nie zamraża wyglądu.
Nie ma jeszcze potwierdzonego czasu życia, klatki, widoku, zakresów po flush,
przypisania zwykłych `entMeshComponent` ani odtworzenia materiałów/deformacji.
Żaden z liczników tego obserwatora nie autoryzuje `visible` lub `occluded`.
Filtr zasłonięcia i maska ID pozostają niewdrożone; nie dodano pustego shadera.

Usunięto z kolektora generowanie ramek dla wszystkich kandydatów frustum.
F8 czyści nakładkę i wyjaśnia w logu brak wyniku widoczności. Istniejący
mechanizm renderowania nakładki pozostaje do podłączenia prawdziwych wyników;
na tym buildzie brak ramek nie oznacza braku widocznych NPC. Dotychczasowy
filtr frustum i diagnostyka powiązań REDGraph pozostają do porównania,
zgodnie z zasadą zachowania ich do czasu zapewnienia działającego następcy.

Weryfikacja w grze tego buildu: wczytać scenę z NPC, nacisnąć F8, poczekać
co najmniej trzy sekundy i odczytać `Native instance sample` oraz
`Native instance observation` w logu pluginu. Pierwszy warunek kontynuacji
to potwierdzenie `installed=true`, rekordów i pasujących proxy bez awarii.
Duże `unreadable_records` lub brak dopasowań wymagają sprawdzenia ABI i
formatu rekordów; nie uznajemy wtedy integracji za potwierdzoną. Próby zmiany
wyglądu/streamingu wymagają dodatkowo rozwiązania czasu życia przed filtrowaniem.
Przygotowanie buildu nie oznacza przeprowadzenia tego testu w grze.

Na tym etapie zapisano zaakceptowaną architekturę i rozpoznano ograniczenia.
Maska, odczyt liczników GPU i filtrowanie zasłonięcia nie są zaimplementowane.
Nie przygotowano buildu sugerującego dostępność tych funkcji.

## 18. Kwestie otwarte

Lista nie wprowadza nowych decyzji. Poszczególne zagadnienia omawiamy kolejno.

- Potwierdzenie buildu zainstalowanej gry, wersji loadera RED4ext
  i zgodności zainstalowanego hosta REDGraph. Rewizję API określa sekcja 11.
- Kwalifikacja NPC, world bounds uwzględniające pozę oraz filtr frustum
  po zweryfikowaniu diagnostyki kamery i ramek referencyjnych.
- Kompletność powiązań siatek NPC (szczególnie głowy), przypisanie pikseli do NPC,
  wybór głębokości sceny i reguła widoczności z uwzględnieniem częściowego zasłonięcia.
- Punkty odczytu komponentów i pozy, ich czas życia oraz obsługa ragdoll.
- Kryterium dowodu synchronizacji i jego ocena dla częściowych danych NPC.
- Właściwy widok renderowania, kamera, pass RGB bez HUD-u i konwencje geometrii.
- Walidacja odczytu GPU i formatów z sekcji 19; docelowa konwersja RGB do PNG.
- Mechanizm stabilizacji sceny i zakres zatrzymywanych aktualizacji.
- Szczegółowy przebieg przechwycenia diagnostycznego bez potwierdzonej synchronizacji.
- Dokładny kontrakt metadanych i plików, konwencja czasu w nazwach oraz
  sposób generowania identyfikatorów bez nadpisywania danych.
- Walidacja zapisu roboczego i sprzątania po awarii z sekcji 19.
- Odbiór skrótów, serii i późnego renderowania komunikatów w aktywnej rozgrywce.
  Interfejs i domyślne wartości opisują sekcje 2 i 8.
- Interfejsy między plikami, lokalizacja nagłówków oraz docelowy sposób dystrybucji
  pluginu. Ręczna instalacja pierwszego etapu jest opisana w sekcji 11.
- Procedury weryfikacji i mierzalne kryteria akceptacji. Nie dodajemy testów
  automatycznych bez omówienia ich konkretnego celu.

## 19. Przechwytywanie dwóch par RGB/depth — build 0.3.0

### Wykonanie i granice synchronizacji

F8 zleca jedno przechwycenie. Dalsze naciśnięcia podczas aktywnego odczytu
lub zapisu są odrzucane. Nie trzeba trafić w konkretną klatkę wejścia.
Własny callback `before CRenderNode_SetStreamlineConstants` przyjmuje pierwszy widok 0,
w którym zasoby pierwszej pary są dostępne. Jest to kandydat na główny widok; wizualną
zgodność z rozgrywką i brak HUD-u trzeba potwierdzić na plikach.

W grafach użytkownika 002/003 dla gry 2.5 jest to człon m2 grupy `TXAA_Blurs`,
przed `ApplyDLSS`, `ApplyFSR2`, `ApplyFSR3`, `ApplyXESS` i `ApplyTXAA`. Grupa
`DoF_MotionBlur` następuje później. `ApplyDLSS` deklaruje odczyt obu wybranych
zasobów: `0x3d7e6258` i `0x61f178d4`. Dlatego kopiujemy tę parę jeszcze przed
przygotowaniem parametrów Streamline i późniejszym użyciem wejść upscalera.
Starszy punkt przed DrawHUD z 0.2.0 został zastąpiony; nie utrzymujemy fallbacku
do późnego obrazu. Brak nowego punktu lub zasobów kończy żądanie błędem.

Drugi callback, przed `CRenderNode_PrepareFeedbackSSRBuffer_PostAA`, działa
w następnej grupie `DoF_MotionBlur`, przed DepthOfFieldSeparable/CombinedBlurs.
Kopiuje ponownie rozwiązany tag koloru `0x3d7e6258` oraz głębię `0x5f3b69e1`
z InitUpscaledDepth. ApplyDLSS przekierowuje tag koloru na wynik upscalera;
nie zachowujemy wskaźnika sprzed DLSS ani tymczasowego hasha celu.

Drugi etap musi mieć ten sam numer klatki hosta i widok co pierwszy. Przejście
do następnej klatki lub brak drugiego etapu odrzuca cały komplet. Nie zapisujemy
samej pierwszej pary. Nazwy pre_dlss/post_dlss określają pozycję względem grupy
upscalerów; mod nie wykrywa aktywnego upscalera i nie wymusza użycia DLSS.

Głębia drugiej pary jest **przeskalowana przez silnik**, utworzona przed DLSS.
Nie jest rekonstrukcją głębi przez DLSS. Nie odczytujemy aktywnego wariantu
filtrowania ani nie gwarantujemy zgodności konturów z temporalnym wynikiem
koloru. Zachowujemy pierwszą parę do porównania; rozpoznanie jest w sekcji 20.

Przechwytywany jest bufor bazowego renderowania sceny, bez przechwytywania
prezentacji i bez dodatkowych klatek Frame Generation. Ustawienia DLSS,
Frame Generation i motion blur pozostają nietknięte. Można też pozostawić
RT/Path Tracing i Ray Reconstruction; ich wcześniejsze efekty mogą już być
obecne w kolorze. Nie deklarujemy braku całej historii czasowej renderera.
Kolor jest przed tonemappingiem, potencjalnie HDR / z preekspozycją; prosty
podgląd DDS może nie odpowiadać jasności/kolorystyce końcowego ekranu.

- Kolor obu etapów: RenderFlow `0x3d7e6258`; głębia przed: `0x61f178d4`, po: `0x5f3b69e1`.
- Użycia obu par są zadeklarowane jako READ | KEEP przez `node_wrap_use`.
- `flow_transition` przełącza tekstury do COPY_SOURCE przez tracker silnika.
- W obrębie każdej pary dwa `CopyTextureRegion` są nagrywane w jednym callbacku
  i na jednej liście. Dwie pary mogą mieć różne listy poleceń.
- Do końca każdego własnego bufora READBACK GPU dopisuje znacznik przez
  `CopyBufferRegion` z własnego bufora UPLOAD. Nie korzystamy z API Dev hosta.
- Wątek CPU wymaga zarówno fence hosta co najmniej `host_frame + 1`, jak
  i prawidłowych, odrębnych znaczników wszystkich czterech kopii. Sygnał N poprzedza graf N, więc sam
  fence N jest niewystarczający. Nie czekamy na GPU w callbacku renderowania.

Metadane w schemacie 3 potwierdzają wspólną klatkę/widok obu etapów, wspólny
callback/listę wewnątrz każdej pary oraz zakończenie czterech kopii GPU.
Nie deklarują jeszcze zgodności pikseli RGB/depth, konwencji Z, przestrzeni
koloru ani synchronizacji z pozą. Dane kamery i NPC nie wchodzą do tego bundle.
Pola `pipeline` opisują domenę klatki i punkty przed rozmyciem oraz
tonemappingiem. `pairs.pre_dlss` i `pairs.post_dlss` opisują osobno etapy,
rozdzielczości, pochodzenie głębi i obie tekstury. Jitter projekcji nie jest jeszcze odczytywany; aktywny viewport
pozostaje `unverified`. Rozmiar DDS jest rozmiarem kopiowanej tekstury, a nie
deklaracją aktywnego viewportu ani rozdzielczości monitora.
Nie zatrzymujemy gry. Upłynięcie 5 sekund przed ukończeniem odczytu odrzuca próbę.
Bufory po anulowaniu/timeout trafiają do `retire` hosta, zamiast być zwalniane
przed wykonaniem ewentualnych opóźnionych poleceń GPU.

### Formaty i limity

Odczytujemy mip 0, slice 0 i plane 0 tekstur 2D bez MSAA. Stencil nie jest
zapisywany. `GetCopyableFootprints` określa rzeczywisty format i wyrównanie;
pracownik usuwa padding wierszy. Obsługiwane są jawnie wymienione formaty
koloru RGBA/BGRA 8-bit, RGB10A2 oraz RGBA float16/float32, a także rodziny
głębokości D16, D24S8, D32 i D32S8. Niezgodny footprint/format odrzuca próbę.
Interpretacje typeless w DDS są jawnie zapisane; wartości nie są przeliczane.

Każda para wymaga identycznych wymiarów RGB/depth; między parami mogą się różnić. Różne rozdzielczości
oznaczają błąd, bez skalowania lub zgadywania mapowania. Dopuszczamy maksymalnie
16384 na wymiar oraz 512 MiB łącznie dla czterech buforów GPU przechwycenia; są to limity ochronne
tego readbacku, nie deklaracja maksymalnej rozdzielczości gry. Obsługę zmian
rozdzielczości zapewnia tworzenie buforów z rzeczywistych deskryptorów żądania.

### Pliki, zapis i błędy

```text
%LOCALAPPDATA%/CyberpunkVisionDataCollector/captures/<capture_id>/
    pre_dlss/
        rgb.dds
        depth.dds
    post_dlss/
        rgb.dds
        depth.dds
    capture.json
```

Katalog LocalAppData ustalamy przez Windows Known Folders, bez ręcznej
konfiguracji ścieżki w modzie. Identyfikator zawiera lokalną datę/czas i pełny
GUID, np. `2026-11-08_12-34-56_00000000-0000-0000-0000-000000000000`.
RGB oznacza bufor koloru sceny: DDS może zawierać cztery kanały i dane HDR.
Konwencja głębokości jest oznaczona `unverified`; nie traktujemy jej jako metrów.

Własny pracownik wykonuje mapowanie ukończonych buforów, kopie wierszy i zapis.
Przed zapisem sprawdza miejsce na wszystkie cztery obrazy z zapasem 1 MiB. Pliki są tworzone jako
nowe, sprawdzamy zapis i `FlushFileBuffers`. Powstają w zarezerwowanym folderze
`.cvdc-writing-<capture_id>`, z markerem właściciela. Po zamknięciu wszystkich
pięciu plików następuje zmiana nazwy na końcowy `<capture_id>`, bez nadpisywania.
Folder roboczy nie jest ukończonym przechwyceniem; po błędzie usuwamy jego
znane pliki. Przy starcie pracownik sprząta rozpoznane pozostałości.
Rozpoznaje marker V2 i podkatalogi obu par oraz przerwane stare zapisy V1.
Przed usuwaniem sprawdza całą zawartość; nie usuwa rekurencyjnie. Nie usuwa
nieznanej zawartości, reparse points ani wcześniejszych ukończonych przechwyceń.
Przy awarii po publikacji folderu komplet danych pozostaje poprawny, nawet
jeśli nie udało się jeszcze usunąć pomocniczego `owner.marker`.

`capture.json` zawiera identyfikator, wersję pluginu, klatkę i widok hosta,
punkt przechwycenia, fence/znaczniki, hashe zasobów, formaty DXGI źródła,
footprintu i DDS, rozmiary oraz stride GPU/CPU. Krótkie statusy i szczegóły są
obecnie w logu pluginu. Powiadomień ekranowych jeszcze nie dodano, aby nie
wprowadzać nowej ścieżki UI przy implementacji readbacku.

### Podział kodu i porządki

- `capture.cpp/.hpp`: żądanie, identyfikator, pracownik, DDS/JSON, zapis i cleanup.
- `frame_readback.cpp/.hpp`: dwa callbacki, stan oczekiwania na drugi etap,
  cztery kopie, kontrola wspólnej klatki/widoku, fence i znaczniki.
- `render_collector.cpp`: połączenie rejestracji readbacku z gotowością REDGraph.
- `plugin.cpp`: start/stop pracownika, F8 i anulowanie przy wyjściu z Running.

Projekt VS pokazuje nowe pliki. CMake pozostaje wspólną konfiguracją budowania.
Usunięto `npc_visibility.cpp/.hpp`, detoury eksperymentu 0.1.1, jego seedowanie
w kolektorze NPC oraz odwołania w buildzie. Kod kolektorów NPC/kamery zachowano.
Nie modyfikujemy ani nie pakujemy DLL REDGraph.

### Sprawdzenie w grze

1. Zainstalować build Release jak w sekcji 11, z oficjalnym REDGraph 0.6.0.
2. Pozostawić używane podczas gry DLSS, Frame Generation i motion blur włączone.
   Wczytać zwykłą rozgrywkę; mod nie przełącza profilu graficznego.
3. Nacisnąć F8. W logu powinno pojawić się `RGB/depth capture requested`,
   a następnie `RGB/depth capture saved` oraz `Capture GPU evidence`.
   Brak obu tekstur, nieobsługiwany format, różne wymiary, brak fence/znaczników
   lub błąd zapisu daje komunikat błędu, zamiast niepełnego bundle.
4. W JSON sprawdzić schemat 3, `same_host_frame_across_pairs=true`,
   `all_four_gpu_markers_verified=true` i oba etapy w `pairs`. W logu oczekiwać
   `all_four_markers=true` i wymiarów czterech obrazów. W katalogu są cztery DDS
   i jeden JSON. Przy dotychczasowym profilu spodziewamy się orientacyjnie
   1485 × 835 przed DLSS i 2560 × 1440 po DLSS; nie są to wartości wymuszone.
   W RenderDoc otworzyć kolory jako RGB, głębię jako R z dopasowaniem zakresu.
   Porównać kontury bliskich i dalekich obiektów w obu parach oraz brak HUD-u
   i motion bluru. Kolor pozostaje HDR przed tonemappingiem. Zachować surową
   głębię; zgodność wymiarów nie dowodzi zgodności konturów.
5. Powtórzyć przy ruchu kamery i NPC, a następnie sprawdzić przytrzymanie F8,
   ponowne żądanie podczas pracy i przełączenie do innej aplikacji.

Nie dodano testów automatycznych. Build i kontrola paczki nie zastępują testu
GPU w docelowej grze; nie deklarujemy jeszcze jego wykonania.

8 listopada 2026 kompilacja Debug i Release 0.3.0 przez projekt VS delegujący
do CMake/Ninja zakończyła się bez błędów i ostrzeżeń. Nowego buildu nie sprawdzono
w grze. Nie dodano klas, plików źródłowych, zależności ani testów automatycznych.
Oficjalny REDGraph pozostaje niezmieniony i nie jest pakowany. Zastąpiony ZIP
0.2.2 usunięto; archiwum użytkownika VisionDataCollector.zip zachowano.

### Historia wcześniejszego zapisu jednej pary

8 listopada 2026 zbudowano konfiguracje Debug i Release przez wersjonowany
projekt Visual Studio delegujący do CMake/Ninja. Sprawdzono eksporty `Main`,
`Query`, `Supports` oraz paczkę Release: DLL kolektora i dwie licencje, bez
DLL REDGraph. Usunięto obiekty kompilacji i nasz ZIP eksperymentu 0.1.1;
nie usuwano niezwiązanego archiwum użytkownika `VisionDataCollector.zip`.

Tego samego dnia przygotowano 0.2.1: punkt przed DrawHUD zastąpiono punktem
przed SetStreamlineConstants, a metadane zaktualizowano do schematu 2.
Debug i Release skompilowano bez ostrzeżeń. Paczka 0.2.1 zastępuje naszą
paczkę 0.2.0. Nie wykonano jeszcze próby w grze z aktywnym DLSS/Frame Generation.

Pierwsza próba użytkownika 8 listopada 2026 na 0.2.1 dotarła do callbacku,
ale trzy żądania F8 zakończyły się `unsupported texture footprint or readback
memory limit exceeded`; nie opublikowano żadnego przechwycenia. Odczytano
log z instalacji gry i potwierdzono brak katalogu przechwyceń.

W 0.2.2 poprawiono błąd formatu płaszczyzny głębokości D32S8: D3D12 kopiuje
plane 0 jako float32 z rodziny R32, a nie 64-bitowy układ widoku SRV/D3D11.
DDS tej płaszczyzny jest teraz `R32_FLOAT`, z 4 bajtami na piksel i bez stencil.
Regułę potwierdza [specyfikacja Microsoft Planar Depth Stencil](https://microsoft.github.io/DirectX-Specs/d3d/PlanarDepthStencilDDISpec.html).
Nie zmienia to wartości głębokości ani nie linearizuje ich do metrów.
Komunikat błędu footprintu rozróżnia RGB/depth i podaje formaty DXGI,
wymiary oraz rzeczywisty/oczekiwany rozmiar wiersza; limit pamięci jest
osobnym błędem. Poprawka wymaga ponownej próby w grze.

Po ponownej próbie odnaleziono ukończony bundle 0.2.2
`2026-11-08_14-18-12_A2E1D9E1-F6C5-49B4-B470-4F4B21A14088`:
obie tekstury mają 1485 × 835, kolor jest RGBA float16, a głębia R32_FLOAT.
Metadane podają wspólny callback/klatkę i potwierdzenie obu znaczników GPU.
Sprawdzono odczyt plików i podgląd; pełna walidacja dopasowania pozostaje otwarta.

## 20. Rozpoznanie InitUpscaledDepth przed decyzją o dwóch parach

8 listopada 2026 odczytano lokalny EXE 2.5 oraz shader z jego oryginalnego
`staticshader_final.cache`. Nie zmieniano moda, gry ani REDGraph. Tymczasowe
pliki wyodrębnionych shaderów zostały usunięte po analizie.

- `CRenderNode_InitUpscaledDepth`, RVA `0x22a0df0`, czyta `0x61f178d4`
  i tworzy/zapisuje `0x5f3b69e1`. W zrzutach grafów 002/003 deskryptor celu
  ma 2560 × 1440 i format silnika 25 (D32FS8).
- Występuje w grupie `Skin_Post_and_Forward_Opaque`, **przed** `TXAA_Blurs`
  i `ApplyDLSS`. Zależności grafu 003 zawierają ścieżkę 53 → 55 → 56 → 57 → 58.
  Nie jest to wyliczenie głębokości po rekonstrukcji obrazu przez DLSS.
- Pełnoekranowy shader PS `e26a1b0e887a05b9d4e4ca2d831bf2f6` pobiera
  pojedynczą teksturę `Texture2D<float>` w t0 i zapisuje `SV_Depth`.
  Kod zawiera dwa warianty wybierane flagą z bufora stałych: bezpośredni
  `TextureLoad` ze współrzędnymi skalowanymi do wejścia oraz dziewięć odczytów
  `SampleLevel` z wagami `[1,2,1; 2,4,2; 1,2,1] / 16`. Współczynniki skali
  i przesunięć pochodzą z buforów globalnych/kamery. Nie odczytano wartości
  flagi podczas wykonywania; nie przypisujemy jej zgadywanej nazwy/opcji.
- Jest to powiększenie/filtracja istniejącej głębi. Nie odtwarza powierzchni
  i detali, których nie ma w wejściu, ani nie odtwarza temporalnej rekonstrukcji
  koloru DLSS. Gałąź filtrująca może mieszać głębokości na granicach obiektów.
- Późniejsze `Forward_NoTXAA` oraz `MaterialBasedPostProcess` deklarują zapis
  do `0x5f3b69e1`; mogą dopisać geometrię. Deklaracja nie dowodzi, że w każdej
  klatce faktycznie zapisano piksele. Do pary po DLSS, ale przed motion blurem,
  potrzebna byłaby wersja tego zasobu dostępna przed późnymi zapisami.
- W `ApplyDLSS` występuje również żądanie typu 7 dla `0x3d7e6258` wskazujące
  na pełnorozdzielczy cel `0xb0352274` w grafie 003. Potwierdza to potrzebę
  rozpatrywania bieżącego zasobu koloru po wykonaniu upscalera, zamiast użycia
  wskaźnika zachowanego przed nim. Tymczasowy hash celu nie jest stałym API.

Propozycja użytkownika: zachować parę RGB/depth przed DLSS oraz dodatkową
parę po DLSS, bez motion bluru, przypisaną do tej samej klatki bazowej.
W drugiej parze głębia musi być opisana jako **powiększona przez silnik**,
z surową parą zachowaną do porównania. Zgodność rozdzielczości nie jest
jeszcze dowodem dokładnego dopasowania konturów. To rozpoznanie poprzedzało
implementację dwóch par w 0.3.0, opisaną w sekcji 19.

## 21. Kamera przy przechwyceniu i porównanie projekcji — build 0.4.0

### Źródło i granice synchronizacji

`engine_block` oficjalnego REDGraph udostępnia ostatnią kopię cb12 i licznik
zapisów. Nie podaje klatki, widoku ani CBV rzeczywiście użytego przez rysowanie.
Odczyt w callbacku nie stanowi samodzielnego dowodu powiązania z obrazem.
Nie dodajemy hooków ani nie zmieniamy REDGraph, aby ukryć to ograniczenie.

Każdy z obu callbacków odczytuje blok przed nagraniem kopii tekstur i ponownie
po nagraniu. Zachowuje pełne 2512 bajtów jako 628 floatów, oba liczniki zapisu,
klatkę/widok obserwacji oraz zgodność bloku między odczytami. To stabilność
podczas nagrywania poleceń, nie podczas ich późniejszego wykonania na GPU.

Układ kandydujący dla 2.5: float4 1–4 world-to-view, 9–12 view-to-world,
13–16 view-to-clip, wektory wierszowe v*M. Sprawdzamy skończoność macierzy,
afiniczność macierzy widoku, residuum pary odwrotnej i odwracalność projekcji.
Zapisujemy też odwrotność projekcji. Nieskończone wartości surowego bloku
są w JSON oznaczone null. Nie uznajemy poprawnej algebry za dowód kamery głównej.

`capture.json` ma schemat 4. Każda `pairs.*.camera` zawiera opisane dane,
`candidate_layout_usable`, `stable_during_copy_recording` i jawne
`engine_frame_view_binding_proven=false`. Brak/niestabilność kamery nie odrzuca
działającego zapisu RGB/depth; wyłącza porównanie kamery dla tej próby.

Tabela `axis_projection_samples` podaje z/w oraz x/w,y/w dla punktów osi widoku
w odległościach 0.1, 1, 10, 100 i 1000 jednostek widoku, z kierunkiem Z wybranym
ze współczynnika macierzy określającego clip.w. To próby projekcji, a nie ustalone
near/far ani odległości w metrach. Pozwalają ocenić kierunek głębi i model projekcji.
Surowe współczynniki przesunięcia projekcji pozostają zachowane. Jitter nie jest
oddzielony od pozostałego przesunięcia projekcji i nie jest oznaczany jako znany.

### Sprawdzenie na dwóch obrazach

Po ukończonym zapisie pracownik zachowuje rzadką chmurę punktów świata
z siatki 96 × 54 próbek natywnej głębi. Korzysta z centrów pikseli,
odwrotności projekcji i view-to-world. Pomija wartości spoza otwartego (0,1).
To maksymalnie 5184 punkty, bez przechowywania poprzednich pełnych obrazów.

Przy następnym przechwyceniu te same punkty świata są rzutowane nową kamerą
na bieżący obraz przed DLSS. Ich z/w jest porównywane z nową głębią sceny
w najbliższym pikselu. Metryka to abs(z/w - depth)/max(abs(depth), 1e-8).
Zapisujemy liczby punktów, medianę i percentyl 95 względnego błędu; brak
porównanych punktów daje null w JSON. Nie używamy przeliczenia na metry.

Dodatkowy `camera_check.dds` zawiera kopię bieżącego RGB przed DLSS z punktami
2 × 2 piksele: zielony dla różnicy do 1% surowej głębi, fioletowy dla większej.
Próg 1% jest jawnym parametrem tej wizualizacji, nie skalibrowaną tolerancją
filtra widoczności. Porównanie nie ma jeszcze obsługi jitteru/subpikselowej
rekonstrukcji, occlusion ani ruchu obiektów. Te zjawiska również dają rozbieżności.
Statyczna ściana o małej zmienności głębi może przypadkowo pasować do złej kamery;
należy użyć sceny z obiektami na różnych odległościach i poruszyć kamerą.

Pierwsza poprawna próba po uruchomieniu gry ustanawia referencję i nie ma
obrazu porównania. Porównujemy zawsze z poprzednim ukończonym przechwyceniem
z użyteczną kamerą, zapisanym w `previous_capture_id`. Wszystkie cztery oryginalne
DDS pozostają bez naniesionych znaczników. Dodatkowy obraz obsługuje aktualnie
używany RGBA16_FLOAT; numeryczne porównanie głębi wymaga R32_FLOAT. Inne formaty
nadal zapisujemy normalnie, bez zgadywanej konwersji diagnostycznej.

### Pliki i procedura próby

- `render_collector.cpp/.hpp`: odczyt kamery, walidacja i projekcja/odwrotna projekcja.
- `frame_readback.cpp/.hpp`: obserwacja przed/po nagraniu każdej pary, przekazanie do pracownika.
- `capture.cpp`: JSON 4, poprzednia chmura, porównanie i opcjonalny camera_check.dds.
- `plugin.cpp`: komunikat gotowości; CMake: wersja 0.4.0.

Nie powstają nowe pliki źródłowe, klasy ani zależności. Dodatkowy DDS jest
uwzględniony w sprawdzaniu miejsca i atomowym zapisie. Cleanup rozpoznaje go
w katalogu nieukończonego przechwycenia; stare ukończone dane pozostają nietknięte.
Po przygotowaniu paczki usunięto zastąpiony ZIP 0.3.0.

1. Zainstalować 0.4.0, zachowując oficjalny REDGraph i używane efekty graficzne.
2. Wybrać nieruchome otoczenie z krawędziami i powierzchniami na różnych
   odległościach, z małą liczbą ruchomych NPC/pojazdów. Zrobić F8, poczekać na zapis.
3. Zrobić kolejne F8 bez ruszania kamerą — kontrola bazowa. Następnie obrócić
   kamerę umiarkowanie, zachowując wspólną część sceny, i zrobić trzecie F8.
   Opcjonalnie powtórzyć po niewielkim przesunięciu postaci.
4. Otworzyć camera_check.dds z drugiego i trzeciego przechwycenia w RenderDoc
   jako RGB. Punkty na niezmienionych, wspólnie widocznych powierzchniach powinny
   przeważnie pozostać zielone. Krawędzie, nowe odsłonięcia i ruchome obiekty mogą
   być fioletowe. Jednolity duży błąd po obrocie sugeruje problem z kamerą/projekcją.
5. Przesłać log z `Camera capture check` i capture.json z tych prób. Liczniki,
   macierze, tabela projekcji i metryki pozwolą rozróżnić brak/niestabilność bloku,
   zmianę projekcji i błędne mapowanie. Nie uznajemy samego zielonego obrazu
   za dowód synchronizacji wszystkich danych NPC.

Weryfikacja tego etapu obejmuje kompilację Debug/Release i kontrolę paczki.
Nie dodano testów automatycznych. Próby w docelowej grze nie wykonano po stronie agenta.

## 22. Naprawa odrzucania przechwyceń — build 0.4.1

W logu sesji 8 listopada 2026, uruchomionej o 19:59, cztery żądania F8
zostały przyjęte, lecz odrzucone przez kontrolę klatki/widoku. Nie był to błąd
klawisza ani zapisu dyskowego. Hash zainstalowanego DLL odpowiadał 0.4.0.
Dotychczasowy błąd nie podawał, czy wykryto zmianę przy callbacku post,
czy dopiero przy następnym pre; nie ustalamy tego na podstawie samego logu.

Druga kopia nie jest już wrapperem przed PrepareFeedbackSSRBuffer_PostAA
w odrębnej grupie DoF_MotionBlur. Zastępuje ją własny węzeł
`CVDC_PostUpscalingCapture` wstawiony oficjalnym node_register po
`CRenderNode_ApplyTXAA`, ostatnim upscalerze w TXAA_Blurs. Obie kopie
są zatem w jednej grupie. Deklaracje READ | KEEP drugiego etapu są realizowane
przez node_use we własnym węźle, poza przekierowaniem tagu w engine Execute.

Pozostaje wymóg tego samego host_frame i widoku. Dochodzi kontrola identycznej
listy poleceń i wątku nagrywającego; nie dopuszczamy łączenia sąsiednich klatek.
Błąd sekwencji podaje teraz etap (post albo next pre), oba numery klatek i widoki.
JSON 4 zawiera same_command_list_across_pairs i same_recording_thread_across_pairs.
Etap drugiej pary to `after CRenderNode_ApplyTXAA in TXAA_Blurs`.
Te ustalenia zastępują lokalizację drugiej kopii opisaną w sekcji 19;
format plików oraz diagnostyka kamery z sekcji 21 pozostają bez zmian.

Zmieniono istniejące frame_readback.cpp/.hpp, capture.cpp, komunikat plugin.cpp,
wersję CMake i dokumentację. Nie zmieniano oficjalnego REDGraph ani instalacji gry.
Po budowie i kontroli paczki usunięto zastąpiony ZIP 0.4.0. Weryfikacja: kompilacja
Debug/Release i kontrola eksportów/paczki. Naprawa wymaga potwierdzenia w grze;
Agent nie przeprowadził próby runtime. Najpierw wystarczy jedno F8 i potwierdzenie
RGB/depth capture saved. Następnie można wykonać próbę trzech przechwyceń kamery.

## 23. Poprawka konwencji głębi diagnostyki kamery — build 0.4.2

Próby użytkownika z 20:20:44, 20:20:48 i 20:20:55 potwierdziły zapis par,
ale porównanie 0.4.1 miało 0 zgodnych punktów, zarówno bez obrotu, jak i po nim.
Przyczyną był błąd naszej rekonstrukcji: macierz cb12 13–16 ma głębię rosnącą
w kierunku dalekiej płaszczyzny, a bufor głębi używa reversed Z. Stabilny blok
kamery i algebraicznie poprawna odwrotność nie wykrywają takiej pomyłki.

Zachowujemy oryginalną view_to_clip. Do unprojekcji i ponownej projekcji głębi
stosujemy oddzielną depth_view_to_clip: clip.z = original clip.w - original clip.z.
Odwracamy dopiero tę macierz. Konwersja wymaga rozpoznanego układu perspektywicznego
2.5 (clip.w = view.z, dodatni współczynnik Z, ujemny wyraz near); inny układ
nie jest automatycznie konwertowany. Nie zmieniamy zapisanych tekstur głębi,
progu 1% ani sposobu doboru próbek.

Odtworzono obliczenia offline bezpośrednio z dostarczonych DDS i JSON.
Dla pary 20:20:44 → 20:20:48 poprawiona projekcja daje 4722 porównane punkty,
94.24% w progu 1% i medianę względnego błędu około 0.000486 (0.0486%).
Dla 20:20:48 → 20:20:55: 4111 punktów, 93.36% i mediana około 0.000496.
Stary wariant daje 0% zgodności w obu przypadkach. Obliczenia korzystały
z macierzy zapisanych w JSON; pozostające błędy obejmują ruch, krawędzie,
odsłonięcia i niepotwierdzone przypisanie bloku/jitteru. Wynik potwierdza
konwencję na tej próbce, nie jest pełnym dowodem synchronizacji kamery z GPU.

Schemat JSON 5 dodaje depth_view_to_clip, depth_clip_to_view i jawny opis
modelu. view_to_clip nadal zawiera oryginalne współczynniki. Tabela próbek osi
używa teraz projekcji zgodnej z głębią. Nie zmieniono filtra NPC ani REDGraph.
Zmiana dotyczy istniejących render_collector.cpp/.hpp, capture.cpp i wersji CMake.
Zaktualizowano dokumentację; zastąpioną paczkę 0.4.1 usunięto po utworzeniu nowej.
Dane użytkownika pozostawiono bez zmian; nie utrzymujemy skryptu analizy.

Weryfikacja: obliczenia na zapisanych danych oraz kompilacja Debug i Release.
Nie dodano testów automatycznych. Nowego DLL nie uruchomiono w grze.
Ponowna próba: taki sam układ dwóch F8 bez ruchu i trzeciego po obrocie kamery.
Na wspólnych statycznych powierzchniach oczekujemy przewagi punktów zielonych;
pojedyncze fioletowe punkty nie oznaczają automatycznie błędu kamery.

## 24. Wynik sprawdzenia kamery 0.4.2 — podstawa do prototypu widoczności

8 listopada 2026 sprawdzono najnowszy log sesji 20:27:07 oraz komplety
20:28:47, 20:28:52 i 20:29:00. Wszystkie trzy żądania zostały zapisane bez
błędów. Pierwszy komplet prawidłowo ustanowił referencję, bez obrazu porównania.
Pozostałe wyniki ponownie obliczono offline z surowych DDS i macierzy JSON:

| Porównanie | Porównane punkty | Różnica do 1% | Mediana względnego błędu |
| --- | ---: | ---: | ---: |
| 20:28:47 → 20:28:52, bez celowego obrotu | 4797 | 4305 (89.74%) | 0.0359% |
| 20:28:52 → 20:29:00, obrót około 6.68° | 4162 | 3597 (86.42%) | około 0.0516% |

Liczby zgodnych punktów zgadzają się z logiem i metadanymi. Różnica w końcowych
cyfrach mediany/percentyla przy powtórzeniu obliczeń wynika z zaokrągleń oraz
próbkowania granic pikseli; nie zmienia wniosku. Nie zmieniano progu 1%.

Sprawdzono lokalną zmienność aktualnej głębi wokół rzutowanych punktów.
W sąsiedztwie 3 × 3 różnicę głębi większą niż 1% bieżącej wartości ma
466/492 niezgodnych próbek w pierwszym porównaniu i 527/565 w drugim.
Po wyłączeniu takich obszarów zgodność wynosi odpowiednio 99.18% i 98.52%.
Dla sąsiedztwa 9 × 9 obszary zmienne obejmują 491/492 i 564/565 rozbieżności.
Jest to opis lokalizacji błędów, nie dowód, że każdy z nich pochodzi wyłącznie
z jitteru lub z granicy obiektu. P95 błędu pozostaje wysoki: około 14.8% i 20.4%.
Nie podnosimy globalnie tolerancji filtra, żeby ukryć ten ogon rozkładu.

Zweryfikowano nagłówki i długości payload wszystkich 12 DDS: przed DLSS
1485 × 835, po DLSS 2560 × 1440, kolor RGBA16_FLOAT, głębia R32_FLOAT.
Wartości głębi są skończone; zera pozostają wyłączone z porównania.
Każdy komplet ma cztery potwierdzone znaczniki i spełniony fence N+1,
wspólną listę poleceń, wątek, widok i klatkę obu etapów. Blok cb12 jest
stabilny podczas nagrywania każdej pary i identyczny między etapami;
licznik zmienia się między przechwyceniami. Residuum macierzy odwrotnych
wynosi od około 2.23e-5 do 7.09e-5. Użytkownik potwierdził przewagę
zielonych punktów w podglądzie.

Ocena: zgodność kamery/projekcji z natywną głębią jest wystarczająca do
rozpoczęcia prototypu filtra zasłonięcia NPC w sprawdzonym profilu 2.5.
Nie jest to pełna kalibracja subpikselowa ani dowód synchronizacji pozy NPC.
Nie zmieniamy engine_frame_view_binding_proven na true: API hosta nadal
nie udostępnia identyfikatora bloku faktycznie zbindowanego przez rysowanie.
W filtrze trzeba osobno ustalić próbki geometrii NPC, ich czas pozyskania
oraz stan niepewny przy krawędziach, braku głębi i niezgodności danych.
Same ramki/bounds nie potwierdzają widoczności pikseli konkretnego NPC.

Ten etap objął analizę danych użytkownika i zapis wyników w dokumentacji.
Nie zmieniono kodu, tolerancji, buildu ani REDGraph. Nie uruchamiano gry
po stronie agenta i nie dodano plików analizy ani testów automatycznych.

## 25. Wykonalność maski instancji z oryginalnych drawów — rozpoznanie

Użytkownik wybrał kierunek maski faktycznie widocznych pikseli NPC, zamiast
traktowania bounds jako końcowego potwierdzenia widoczności. Ten etap jest
analizą możliwości; nie oznacza gotowej integracji ani nowego buildu.
Sprawdzono nagłówki i implementację przypiętego, oficjalnego REDGraph 0.6.0.
Nie zmieniono zależności, kodu moda ani instalacji gry.

### Co jest potwierdzone

- rg_host.h: draw_subscribe przekazuje rg_draw_info (rodzaj draw, liczby,
  base_vertex, start_instance). Nie ma tu NPC, proxy, identyfikatora komponentu
  ani rozpiski właścicieli instancji zbatczowanego draw.
- draw_companion_register/request i src/core/passes.cpp: host może nagrać
  ten sam draw, z tymi samymi argumentami bezpośrednimi/indirect i zachowanymi
  root arguments, buforami oraz pozostałymi etapami oryginalnego PSO. To droga
  do ponownego użycia deformacji gry bez własnego odtwarzania skinningu.
- Companion dziedziczy również render targets i stan wiązań gry. Samo ustawienie
  formatu w rg_pso_state nie tworzy ani nie podpina osobnego celu maski.
  pass_after_draw daje dostęp do listy, ale host nie odtwarza automatycznie
  render targets, viewportów, scissorów i VB/IB. Własny pas musi mieć kompletną
  kontrolę i odtworzenie takiego stanu albo korzystać z osobnego, bezpiecznie
  zadeklarowanego wyjścia UAV.
- Zamiana PS na stały kolor nie zachowuje discard/alpha testu oryginalnego
  materiału. Zachowanie oryginalnego VS nie wystarcza do zgodnej maski włosów,
  wycinanych ubrań, dissolvu i przezroczystości. Potrzebne jest zachowanie
  właściwej logiki materiałowej i jawna definicja pikseli częściowo przezroczystych.
- Powtórka wykonana zaraz po NPC nie zna jeszcze wszystkich późniejszych
  zasłaniających powierzchni. Wynik musi być rozstrzygnięty względem końcowej
  głębi właściwego etapu, nie tylko stanu depth w chwili pierwszego draw.

### Brakujące połączenie

Pełna ścieżka musi mieć postać: NPC → komponent → proxy → każda instancja
konkretnego draw → geometria po deformacji → pokrycie materiałowe → test
końcowej głębi → maska ID. Tożsamość shadera, siatki, materiału ani start_instance
nie zastępuje globalnego ID NPC. Wspólny draw może obejmować kilka postaci.
Wnioski z sekcji 17 pozostają aktualne: batch +0x50 nie jest właścicielem
całego draw. Publiczne API nie dostarcza brakującej rozpiski. Nie znaleziono
potwierdzonego GPU klucza instancji, który można już powiązać z naszym NPC ID.

Wniosek: oficjalne API potwierdza możliwość powtórzenia rysowania, ale nie
kompletną maskę NPC. Wymagana jest własna integracja po stronie moda, która
ustali właściciela każdej instancji i zachowa powiązanie przez batching/flush.
Nie wznawiamy dawnego obserwatora adresów jako rzekomo gotowego rozwiązania.
Pełne ABI, lifetime i przekazanie właściciela do shadera nadal nie są potwierdzone.

### Rozważona alternatywa RT

mesh_proxy_bvh_desc udostępnia dla śledzonego proxy ostatni opis instancji RT:
klatkę, InstanceID, transformację i adres GPU BLAS. Własny TLAS nad takimi BLAS
oraz RayQuery mogłyby ominąć rasteryzacyjny batching i użyć geometrii RT gry.
Nie jest to jednak obecnie kompletne rozwiązanie:

- mesh_proxy_subscribe jawnie nie zgłasza m.in. morph heads i distant crowd;
  rejestr implementacji ma 4096 slotów. Samo wybranie NPC dopiero przy F8 nie
  odzyska proxy pominiętych wcześniej przez subskrypcję;
- opis BLAS jest ostatnim opisem, nie gwarancją aktualności i gotowości budowy
  względem naszej klatki; surowy adres GPU nie daje nam własności jego pamięci;
- geometria/LOD/materiały RT nie muszą zgadzać się z rasteryzowanym RGB,
  a proste RayQuery nie odtwarza oryginalnych any-hit/alpha shaderów gry.

Dlatego nie uznajemy wariantu RT za gotową zamianę ani pełną maskę RGB.
Nie włączano hooków BVH, nie wykonywano swap/hide i nie zmieniano hosta.

### Warunek przejścia do implementacji

Przed deklaracją gotowego sposobu potrzebna jest potwierdzona ścieżka
instancja draw → NPC oraz strategia zachowania pokrycia oryginalnego materiału.
Pierwszy pionowy fragment musi dawać maskę jednego NPC, z drugą postacią
używającą tej samej siatki jako kontrolą rozdzielenia, przy animacji i zasłanianiu
przez scenę. Nie wystarczą liczniki adresów ani maska wszystkich skinned meshes.
Na tym etapie nie uzgodniono nowych plików implementacji i nie dodano shadera,
pustego modułu, zależności ani buildu sugerującego gotową funkcjonalność.

## 26. Wersjonowany host i jedna paczka — 0.5.0

Zaakceptowano utrzymywanie źródeł i własnych zmian REDGraph w tym repozytorium.
Bieżący zakres wdraża strukturę, wspólny CMake, dwa projekty VS, CPack ZIP,
manifest i handshake wersji. Zmiany hosta cvdc.1 dotyczą pochodzenia buildu,
logu i kontraktu identyfikacji; nie wdrażają maski ani nowych hooków renderera.
Szczegóły różnic i aktualizacji są w redgraph-integration.md.
Zastąpiono pobieranie nagłówków redgraph_sdk lokalnym snapshotem i usunięto
stary checkout/subbuild/build zależności. Poprzedni własny ZIP 0.4.2 zastąpiono
paczką 0.5.0. Nie zmieniano instalacji gry ani przechwyceń użytkownika.

## 27. Zakresy instancji i NPC ID — 0.6.0 / cvdc.2

Wdrożono pierwszy etap mapowania przy rzeczywistych drawach. Zapis obejmuje
zakresy dodane do obu rodzajów buforów partii, ich właścicieli i kontrolę flush,
klatki, generacji oraz liczby instancji. Nie przypisuje całego drawu ostatniemu
proxy. Osobny rejestr właścicieli skinned uniezależnia etap od limitu 4096 proxy.
Nie implementowano maski pikseli, shaderów masek ani odrzucania NPC.

Punkty ABI, pliki, format JSON 7, flagi niepewności oraz procedurę próby opisuje
[redgraph-integration.md](redgraph-integration.md), sekcja właścicieli instancji.
Nowe adresy i sygnatury 2.5 należą do engine_250.hpp; upstream engine_231.hpp
pozostaje bez przemianowania. Podniesiono rewizję integracji do cvdc.2,
instance_owner_api_version do 1, mask_api_version pozostaje 0.

Weryfikacja obejmuje dezasemblację lokalnego EXE i jego call sites, kompilację
Debug/Release oraz kontrolę wspólnej paczki. Nie dodano testów automatycznych.
Nie wykonano próby DLL w grze po stronie agenta. Poprawność mapowania dwóch
NPC i zachowania podczas animacji/streamingu pozostaje do potwierdzenia.
Po utworzeniu nowej paczki usunięto zastąpiony ZIP 0.5.0. Nie zmieniano instalacji
gry ani dotychczasowych przechwyceń.

## 28. Pierwsza próba mapowania instancji — wynik 0.6.0

Logi sesji 8 listopada 2026 22:20:40 i trzy komplety 22:25:13/18/21 potwierdzają
założenie pięciu hooków, brak błędów owner API i zapis 99/113/101 zakresów NPC.
W każdej próbie rozpoznano te same ID 499, 501, 511. Sprawdzono granice zakresów,
liczby instancji, klatki, widok oraz spójność generacji. Nie znaleziono naruszeń.
Ta sama siatka występuje dla dwóch różnych NPC, z odrębnym przypisaniem.
Nie zaobserwowano dwóch różnych NPC w jednym drawie; ten wariant nadal wymaga
potwierdzenia. Liczba ID nie jest liczbą postaci widocznych w RGB.
Pierwsze mapowanie skinned uznano za działające w tej sesji i wystarczające
jako podstawa próbnej maski. Pełna maska, morph heads, tłum i zachowanie przy
streamingu nie są potwierdzone. Szczegóły liczb i ograniczeń zapisano w
[redgraph-integration.md](redgraph-integration.md), sekcja wyniku próby.
Ten etap jest analizą logów i danych użytkownika, bez zmian kodu i buildu.


## 29. Próba maski jednego NPC — 0.7.0 / cvdc.3

Użytkownik zatwierdził replay rzeczywistej geometrii wybranego NPC dla
zweryfikowanych opaque, do własnych buforów, z porównaniem z natywnym depth.
Wybieramy NPC najbliżej środka projekcji bounds; bounds nie wyznaczają maski.
Do zapisu trafia `npc_mask.dds` (R32_UINT, 0/1) obok istniejących par RGB/depth,
z tej samej klatki. Maska ma rozdzielczość `pre_dlss/`, bez resamplingu po DLSS.
W JSON `npc_mask` zapisujemy ID NPC, liczbę drawów/pikseli i pominięcia materiałów
z shader/mesh hash i przyczyną; nazw materiałów nie zgadujemy.

`coverage_complete=false` oraz `ground_truth_validated=false`: bez włosów,
alpha-test/dissolve, nieznanych shaderów i niemapowanych głów/crowd. Zmiana nie
jest jeszcze filtrem wszystkich NPC. Zmiany stanu gry są przywracane po draw,
zaś błędy synchronizacji lub zasobów odrzucają całe przechwycenie.

Dokładne pliki, bramki PSO, tolerancja głębi, limity i instrukcja porównania
zapisane są w [integracji REDGraph](redgraph-integration.md#próbna-maska-jednego-npc--kolektor-070--cvdc3).
Próba w grze tego wydania nie została jeszcze wykonana.


## 30. Naprawa synchronizacji i maska po DLSS — 0.8.0 / cvdc.4

Użytkownik zatwierdził maskę dla pary po DLSS, z kontrolą głębi, przy zachowaniu
oryginału natywnego. Ten etap zastępuje sposób zamykania i zapisu maski z sekcji 29.

- GPU: clear -> dopuszczone drawy -> snapshot po ApplyTXAA. Kolejność wynika z
  rzeczywistych krawędzi submission typu 1 w grafie bieżącej klatki; nie z czasu CPU.
- Zasoby powstają przed docelową pełną klatką. Równoległe nagrywanie list CPU
  nie odcina drawów, które na GPU poprzedzają snapshot.
- Pliki: pre_dlss/npc_mask.dds i post_dlss/npc_mask.dds, R32_UINT 0/1.
- Odwzorowanie jest punktowe, zgodne ze sprawdzoną gałęzią InitUpscaledDepth,
  a każdy dodatni piksel przechodzi kontrolę przechwyconego post depth.
- JSON 9 opisuje graf, synchronizację, obie maski, zgodność depth i pominięcia.
  Nie oznaczamy wyniku jako dokładnej segmentacji DLSS ani pełnego ground truth.
- Materiały i jedna osoba pozostają w dotychczasowym, częściowym zakresie.

Szczegółowe pliki, dowody odczytu shadera i poprzednich przechwyceń, kontrakt
API 2, ograniczenia i próba w grze są w
[integracji REDGraph](redgraph-integration.md#synchronizacja-gpu-i-maska-po-dlss--080--cvdc4).


## 31. Oryginalne shadery i alpha-test — 0.9.0 / cvdc.5

Użytkownik zatwierdził zachowanie oryginalnych VS/PS w przebiegu do własnego
bufora głębi, bez RTV. Zastępuje to stały PS i osobny kolorowy bufor maski.
Zachowujemy discard oraz shader depth, a etykietę wyprowadzamy z własnego depth
po porównaniu ze sceną. Pozostają obie maski i dotychczasowa synchronizacja GPU.

Rozszerzono zweryfikowane PS i VS, w tym warianty metalu, naklejek i solid włosów.
Shadery z zapisami UAV, niezweryfikowane, wymuszające wczesną głębię oraz
materiały z blendingiem nie są odtwarzane. Ich pominięcia pozostają jawne.
Nadal jeden NPC; brak pełnego morph/crowd i reguły pokrycia półprzezroczystości.

Readback obejmuje pięć obrazów i pięć markerów. Mask API 3 i JSON 10 opisują
oryginalny PS, brak celów koloru oraz zakresy z discard/SV_Depth. Usunięto
stały shader, RTV maski i powiązane elementy CMake. Nie dodano runtime kompilatora.
Mechanizm depth-only sprawdzono jednorazowo na WARP; pełna walidacja w grze
pozostaje otwarta. Szczegóły w
[integracji REDGraph](redgraph-integration.md#oryginalne-shadery-i-depth-only--090--cvdc5).


## 32. Wszystkie osoby i maska instancji — 0.10.0 / cvdc.6

Użytkownik zatwierdził zbieranie wszystkich kandydatów frustum z zachowaniem
przypadków niepewnych. Usunięto wybór NPC według środka kadru. Każdy kandydat
ma własną warstwę depth; compute resolve tworzy R32_UINT labels 1..N na podstawie
zgodności z depth sceny. Konflikt właścicieli nie jest rozstrzygany arbitralnie.
Widoczne ID wynikają z dodatnich pikseli maski po DLSS; częściowe zasłonięcie
nie usuwa całej osoby. Pokrycie materiałów pozostaje częściowe, a brak pikseli
może oznaczać zasłonięcie lub nierozwiązane pokrycie geometrii/materiałów.

Pozostają obie maski, pięć odczytów GPU i certyfikat kolejności submission.
JSON 11 dodaje etykiety/ID, liczby pikseli i dokładne stany PSO pominięć, aby
zidentyfikować ograniczenie włosów. Nie przedstawiamy tego jako naprawy włosów.
Próba rzeczywistego CS na WARP przeszła; weryfikacja w grze jest otwarta.
Szczegóły w [integracji REDGraph](redgraph-integration.md#maski-wszystkich-kandydatów--0100--cvdc6).


## 33. Włosy: oryginalne shadery i stencil — 0.11.0 / cvdc.7

Dwa zweryfikowane VS włosów dodajemy do listy bezpiecznych shaderów.
Dla dwóch PS hair_gbuffer_velbuff_solid dopuszczamy EQUAL na stencil tylko
z zachowaniem oryginalnych danych stencil i brakiem zmian tego bufora.
Nie zastępujemy EQUAL przez ALWAYS. Własne warstwy głębi są D32S8; przed
powtórzeniem draw kopiujemy oryginalną płaszczyznę stencil do warstwy NPC.
Oryginalny StencilRef, read mask, discard i shader depth pozostają aktywne.
Nie modyfikujemy buforów gry ani shaderów; blending i zapisy UAV są pomijane.

Warunkiem replay jest znany deskryptor DSV i stan jego płaszczyzny stencil
z obserwowanych barier na tej samej liście poleceń. Nieznane dane ujawniamy
w omissions, bez domyślnego stanu zasobu. Stan źródła jest dokładnie przywracany.
Limit payloadu własnych tekstur: 512 MiB po podwojeniu rozmiaru warstw do 8 B/px.
JSON 12 i mask API 5 dodają stencil_copied_ranges; log ma stencil_copied.
Zakres plików: instance_mask.cpp, include/rg_host.h, capture.cpp, manifest,
wersja CMake i dokumentacja; bez nowych projektów ani utrzymywanych testów.
Szczegóły i kryteria próby w grze opisuje sekcja włosów w integracji REDGraph.


## 34. Naprawa hooków deskryptorów — 0.11.1 / cvdc.8

0.11.0 powodował crash przy starcie gry przez pominięcie CreateSampler w układzie
metod ID3D12Device. Właściwe sloty: CreateDepthStencilView=21, CreateSampler=22,
CopyDescriptors=23, CopyDescriptorsSimple=24. Instalacja i odpinanie hooków
pozostawiają sampler nietknięty. Zasady maskowania i kontrakt API 5 nie zmieniają
się; zmiana tożsamości hosta na cvdc.8 wymusza instalację zgodnej pary DLL.

Układ potwierdzono z Windows SDK, a rzeczywiste podłączenie hooków sprawdzono
na WARP i lokalnym GPU, łącznie z tworzeniem samplerów, kopiami deskryptorów
DSV/samplerów oraz odpinaniem/ponownym zakładaniem. Nie zastępuje to próby startu
gry i F8. Wcześniejsza próba kopiowania stencil nie sprawdzała instalacji hooków.


## 35. Statyczne rigi i powiązania widocznych NPC — 0.12.0

Zakres zaakceptowany: inwentaryzacja komponentów kandydatów i statycznych definicji
rigów, bez odczytu aktualnej animowanej pozy. Po odczycie maski zachowujemy wpisy
npcs[] tylko dla targetów z postPixels>0, zgodnie z dotychczasową regułą widoczności.
Każdy taki wpis ma npc_id, mask_label i liczniki pikseli obu masek. Zachowujemy NPC
również przy braku rigów. Brak widocznych osób oznacza npcs=[], bez katalogu rigs.

Powiązanie jest bezpośrednie: npc_id -> components[] -> rig_id / rig_ref.
Komponenty mają indeks lokalny dla NPC/przechwycenia, CRUID (hex), nazwę i klasę
(CName hash, tekst lub null ze statusem), enabled, kind oraz rig_status.
Nie rozwiązujemy jeszcze zależności skinning bindings. Skinned mesh nie otrzymuje
fikcyjnego wskazania na root; taki brak ma jawny status. Odczytywany jest Ref<animRig>
z entAnimatedComponent i jego klas pochodnych, także dla dodatkowych rigów.
Nie wymuszamy ładowania zasobów. Brak tokenu/niezaładowany zasób/błąd ładowania
mają status przy komponencie. Dostępny komponent może istnieć bez dostępnej definicji.

Definicje w rigs/rig_<numer>.json zawierają pełne bone_names (hash i tekst),
parent_indices, reference_transforms_local/model (QsTransform), track_names oraz
reference_tracks. Każde pole ma field_status. expected_bone_count jest null, jeśli
nagłówek nie był czytelny, read_bone_count opisuje faktyczną kopię. Nie podstawiamy
zerowych/identycznościowych transformacji. Nie redukujemy do COCO-17.
Wektor zachowuje X,Y,Z,W, kwaternion i,j,k,r. Przestrzenie local/model są zgodne
z nazwami referencePoseLS/MS z SDK; jednostki pozostają engine_native, bez
niezweryfikowanej konwersji na metry. To referencja assetu, nie ragdoll ani animacja.

Wspólny załadowany obiekt animRig jest kopiowany raz w przechwyceniu. Uchwyty
zasobów przypinają jego życie podczas kopiowania; nie są przekazywane workerowi.
Identyfikator rig_1, rig_2 itd. jest lokalny dla przechwycenia, nie sesji czy całego
datasetu. Hash ścieżki i hash silnika są zapisywane osobno jako hex. Nie łączymy
różnych obiektów jedynie dlatego, że mają podobne nazwy lub ten sam hash ścieżki.
Definicje nieużywane przez widocznych NPC nie są zapisywane na dysku.

Odczyt na wątku gry następuje przed mask_arm i wyborem pełnej przyszłej klatki.
Sprawdzamy przez RTTI offset/rozmiar pola rig oraz tablic boneNames, referencePoseMS,
trackNames i referenceTracks względem przypiętego SDK. Adres GetProperty jest
rozwiązywany z jawną kontrolą braku, bez fatalnego fallbacku SDK. Pozostałe pola
pochodzą z układu animRig w SDK. Bufory kopiowane są przez ReadProcessMemory;
sprawdzamy nagłówki tablic przed/po kopiowaniu, liczby i pojemności, skończoność
transformacji i tracków, normę kwaternionu (odchylenie squared norm <=0.02), zakres
rodziców oraz brak cykli. Limit 32768 wpisów odpowiada zakresowi int16 rodziców;
budżet kopiowanych danych statycznych wynosi 64 MiB. Przekroczenia mają jawne
statusy braków. Odczyt nie dowodzi niezmienności wiązania komponent->rig aż do draw;
metadata mówią component_binding_at_render_frame=not_verified.

Zapis jest częścią dotychczasowej transakcji pending -> rename. Rozmiary JSON rigów
są wliczone w kontrolę wolnego miejsca. Przed publikacją sprawdzamy, że każde
odwołanie widocznego NPC ma definicję. Sprzątanie rozpoznaje wyłącznie własne
rig_<cyfry>.json w rigs/; obcy plik lub reparse point powoduje odmowę sprzątania.
Nie zmieniamy danych istniejących przechwyceń. Log Static rigs podaje liczbę
widocznych NPC, bezpośrednich powiązań komponentów i zapisanych definicji.

Pliki: game_collector.cpp/.hpp (bezpieczny odczyt i własne DTO),
render_collector.cpp/.hpp (dołączenie snapshotu do tego samego żądania),
frame_readback.hpp (przenoszenie go w CapturedFrame.instances), capture.cpp
(JSON, pliki, błędy i sprzątanie), wersja CMake i dokumentacja. Bez nowych projektów,
klas narzędziowych, zmian hosta REDGraph i utrzymywanego zestawu testów.

Do próby: zainstalować cały ZIP 0.12.0 i wykonać F8 na kilku osobach, również
z różną odzieżą/wyglądem. Sprawdzić log Static rigs, npcs[] w capture.json i każdy
rig_ref. Powiązanie npc_id/mask_label musi odpowiadać tabeli npc_mask.targets,
liczniki kości i długości tablic muszą być zgodne, a współdzielony rig ma jeden
plik. NPC z brakami musi pozostać w zapisie z przyczyną. Sprawdzić też przechwycenie
bez widocznych NPC. Odczytu pozy ani ich synchronizacji jeszcze nie testujemy.


Weryfikacja 0.12.0: Release i Debug skompilowane przez solucję VS. Jednorazowa
próba rzeczywistych funkcji serializacji i RemovePending sprawdziła escaping
nazw, null/status przy brakach, dokładne hashe, powiązanie dwóch widocznych NPC
z jedną definicją (w tym kilka komponentów tego samego NPC), odrzucenie osoby
bez pikseli oraz odmowę usunięcia obcego pliku w rigs/. Kontrolowany własny
katalog rigów został usunięty prawidłowo. JSON sprawdzono parserem. Próbę i jej
artefakty usunięto; nie dodano utrzymywanego zestawu testów.
ZIP zawiera sześć plików zgodnych z Release; REDGraph DLL jest identyczny
bajtowo z zainstalowanym cvdc.8. Poprzedni ZIP usunięto z build/; nie zmieniano
instalacji gry ani danych przechwyceń. Nie wykonano odczytu rzeczywistych rigów
w grze. To, jakie pola faktycznie udostępnia runtime, wymaga najbliższej próby F8.


## 36. Odczyt rigów wyłącznie po potwierdzeniu widoczności — 0.12.1

Zastępuje moment odczytu z sekcji 35. Nie zbieramy już definicji dla wszystkich
kandydatów przy armowaniu F8. W tym miejscu pozostaje wyłącznie selekcja
frustum/tożsamości potrzebna masce. Odczyt rigów następuje dopiero po odczycie
GPU i wyliczeniu końcowej maski post-DLSS z kontrolą głębi. Warunek kwalifikacji
jest ten sam co widocznych ID: postPixels>0. Nie wystarcza nativePixels>0 ani
samo potencjalne znajdowanie się w kadrze.

Worker przekazuje wyłącznie numery widocznych ID do funkcji RequestVisibleNpcRigs.
UpdateNpcInstanceCapture, wywoływane w Running update, odczytuje komponenty
oraz zasoby tylko tych NPC. Kolejka obejmuje jedno istniejące przechwycenie,
bez odrębnego mechanizmu zbierania kandydatów lub nowych plików źródłowych.
Oryginalne silne uchwyty kandydatów pozostają do czasu zebrania danych, po czym
są zwalniane na wątku gry. Podczas odczytu lokalne kopie uchwytów chronią także
przed równoległym anulowaniem. Brak zarejestrowanej/attached encji ma jawny status;
nie zastępujemy jej innym NPC. Wynik jest akceptowany tylko dla tego samego frame
i stanu żądania, co zapobiega przypisaniu anulowanej pracy do nowej próby.
Nie trzymamy mutexu callbacków podczas odczytu rejestru lub assetów.

Brak widocznych NPC kończy krok bez wywoływania kolektora rigów. Błąd odczytu
ma collection_status=failed, a przekroczenie 5 s oczekiwania na wątek gry:
game_thread_collection_timeout. Poprawne obrazy i maska pozostają zapisywane
z jawnymi brakami inwentaryzacji przy NPC. Anulowanie lub zamknięcie pluginu
przerywa oczekiwanie. Żądanie nie może bez końca blokować kolejnych F8.

capture.json ma schemat 14. rig_inventory.source_phase to
game_thread_after_post_dlss_mask_readback. collection_status i read_npc_count
opisują faktyczny odczyt; log Static rigs podaje visible_npcs i read_npcs.
Wiązanie komponent->rig dotyczy chwili późniejszego odczytu, nie jest dowodem
jego niezmienności od renderowania. Nadal bez dynamicznej pozy. Sposób zapisu
NPC->komponent->rig i definicji pozostaje taki jak w sekcji 35.

Zmiana nie zmniejsza warstw maski GPU. W logu sesji 2026-11-09 10:46:28
udane F8 11:15:03 miało 8 kandydatów. Próby 11:15:07, 11:15:13 i 11:15:34
odrzucono dla 128, 120 i 130 kandydatów (RG_E_FULL). Dla 1485x835 payload
warstw wynosiłby odpowiednio ok. 1225, 1149 i 1244 MiB, ponad limit 512 MiB.
To oddzielne ograniczenie algorytmu maski, niezwiązane z odczytem rigów; nie
zwiększamy tu limitu ani nie obcinamy kandydatów. Tamte przechwycenia pochodziły
jeszcze z kolektora 0.11.1 i nie zawierały rigów, więc nie walidowały ich odczytu.

Pliki zmiany: game_collector.cpp/.hpp, render_collector.cpp/.hpp, capture.cpp,
wersja CMake i dokumentacja. Host cvdc.8 / mask API 5 pozostaje bez zmian.


Weryfikacja 0.12.1: Release i Debug skompilowane. Jednorazowa próba rzeczywistych
funkcji Request/TakeVisibleNpcRigs, UpdateNpcInstanceCapture i anulowania,
z zastąpionym odczytem assetów (bez gry), potwierdziła: 130 kandydatów -> dokładnie
6 ID z postPixels>0, brak odczytów na workerze, odczyt na wątku aktualizacji,
kontrolę frame, pusty wynik bez kolektora dla braku widocznych osób, anulowanie,
status failed po wyjątku oraz poprawną następną próbę i zwolnienie uchwytów.
Próba nie potwierdza odczytu rzeczywistych zasobów ani ich zawartości w grze.
Sześć plików ZIP porównano z Release; REDGraph DLL jest bez zmian. Poprzednią
paczkę i pliki próby usunięto z build/. Dokumentacja i AGENTS opisują nowy moment
odczytu. Próba F8 wersji 0.12.1 w grze pozostaje do wykonania przez użytkownika.


## 37. Jeden bufor i oszczędny zapis pikseli GPU — 0.13.0 / cvdc.9

Zastępuje pełnoobrazowe warstwy każdego kandydata. Nadal kwalifikujemy wszystkich
kandydatów frustum, zachowujemy niepewnych i nie obcinamy listy z powodu liczby
warstw. Zasoby domyślne: jeden R32G8X24_TYPELESS D32S8 scratch, R32_UINT heads
oraz labels, structured buffer entries (16 B/wpis, 128 MiB przy co najmniej jednym
kandydacie), 16 B RAW control i dotychczasowa prywatna kopia głębi sceny.
Dla zera kandydatów pula ma jeden wpis, bez niepotrzebnej alokacji 128 MiB.

Po każdym obsługiwanym zakresie draw czyścimy tylko głębię scratch, kopiujemy
oryginalny stencil dla dopuszczonych PS włosów i powtarzamy oryginalne VS/PS do
prywatnego DSV. Zasoby wejściowe shaderów są używane od razu przy oryginalnym draw,
bez odkładania replay na późniejszy moment, gdy mogłyby zmienić zawartość.
Compute merge przegląda piksele scratch i dopisuje wyłącznie skończoną dodatnią
głębię <=1. Wpis listy piksela zawiera label, bity float głębi, next i reserved.
Ten sam NPC w tym samym pikselu ma jeden wpis z max głębokością (reversed Z),
aktualizowany również pomiędzy materiałami/drawami. Geometria zasłoniętych
kandydatów również może zająć wpisy; nie nazywamy puli zbiorem tylko widocznych
pikseli przed końcowym porównaniem z głębią sceny.

Jeden wątek przypada na piksel w dispatchu. Draw/merge są porządkowane barierami
przejścia scratch i globalną barierą UAV po dispatchu. Atomowy jest globalny
alokator wpisów i flagi błędów; listy danego piksela nie są równolegle zmieniane
przez inne wątki tego dispatchu. next jest indeksem+1, 0 kończy listę; wskaźniki
muszą maleć i mieścić się w capacity, label w 1..target_count. Traversal ma też
limit target_count. Nie używamy atomików 64-bit ani arbitralnego limitu 52/128 NPC.

StartRender zeruje heads i control na GPU, przed drawami według certyfikowanego
łańcucha typu 1. ClearUAV używa GPU deskryptora z shader-visible heap i kopii CPU
z oddzielnego CPU-only heap. Bufory entries/control zaczynają w COMMON i są jawnie
przełączane do UAV. Kolejne replays używają tego samego scratch; brak alokacji
powierzchni zależnej od liczby NPC. Dotychczasowy limit 512 MiB payloadu nadal
obowiązuje dla dużych rozdzielczości. Szacunek max payloadu to pixels*24+pool+16;
przy 1485x835 i niepustej liście jest to 163977144 B (ok. 156.4 MiB), niezależnie
od liczby kandydatów. Nie jest to pomiar całej pamięci sterownika ani GPU czasu.

Po merge przywracamy PSO, OM, oba oryginalne descriptor heaps i wszystkie znane
graphics root descriptor tables (do 64). Compute-root jest niezależny od graphics;
nie modyfikujemy graphics root constants/descriptors, viewportu, scissora, IA ani
StencilRef. Śledzimy SetDescriptorHeaps (28), SetGraphicsRootSignature (30) i
SetGraphicsRootDescriptorTable (32), zgodnie z SDK; ExecuteBundle (27) unieważnia
wiedzę o graphics root. Reset/ClearState i zmiana root/heap unieważniają właściwe
wartości. Nieznane wiązania powodują jawne pominięcie zakresu. Prywatne zmiany
heaps podczas merge omijają tracker, bo zaraz odtwarzamy oryginalny stan.
BeginMask i post callback zgłaszają RG_PASS_TOUCHED_STATE również po błędzie,
jeśli mogły zmienić stan. Wszystkie heap i zasoby są zwalniane przez retire/fence.

Końcowy resolve nadal działa po upscalingu i porównuje listy z prywatną kopią
natywnej głębi tej samej klatki. Zachowuje dawną tolerancję, per-NPC najbliższą
głębię i UINT_MAX dla pasujących kilku NPC. Jedna globalna najbliższa osoba nie
zastępuje pełnej listy kandydatów piksela. Maski natywne i post, ich format,
odwzorowanie i reguła widoczności pozostają bez zmian. Rigi nadal są odczytywane
wyłącznie dla końcowych widocznych ID.

control[0] to próby alokacji, control[1] flagi: wartość 1 oznacza przepełnienie,
wartość 2 niepoprawną listę. Pojemność produkcyjna to 8388608 wpisów.
Próba alokacji poza nią ustawia błąd i blokuje dalsze merge; nie zapisuje poza
buforem ani nie obcina po cichu NPC. Status jest kopiowany z GPU przed ostatnim
z pięciu dotychczasowych markerów. Worker wymaga fence N+1 oraz wszystkich
markerów, odczytuje status i odrzuca próbę przy dowolnej fladze albo count>capacity,
zanim przekaże wynik do rigów i SaveCapture. Poprzednie ukończone dane pozostają.

JSON 15 zapisuje npc_mask.sparse_storage: working_depth_bytes, pool_bytes,
entry_capacity, entries_used, gpu_flags, estimated_max_payload_bytes,
merge_dispatches i reject_entire_capture. Stare layer_bytes usunięto. Log Sparse
mask pokazuje wykorzystanie, a odmowa zawiera count, capacity i flags. Nie są to
pomiary GPU czasu; koszt dodatkowego dispatchu i przywracania stanu wymaga próby.
Pokrycie materiałów i ground truth nadal są jawnie częściowe/niezweryfikowane.

Pliki: instance_mask.cpp (scratch, pula, dwa wbudowane CS, stan i hooki), rg_host.h
(mask API 6, status), frame_readback.cpp/.hpp (16 B readback i odrzucenie błędu),
capture.cpp (JSON/log), CMake (oba entry pointy DXC), UPSTREAM.json (cvdc.9),
AGENTS i dokumentacja. Bez nowych projektów i runtime kompilatora shaderów.


Weryfikacja 0.13.0: Release i Debug zbudowane przez solucję VS. Jednorazowy program
kompilował rzeczywisty instance_mask.cpp i wygenerowane shadery, z zastąpieniem
odczytu gry przez stały blok wymiarów/widok/graf. Używał własnych testowych VS/PS
z odczytem tekstury, discard i SV_Depth, bez shaderów gry. Na WARP i lokalnym GPU
z warstwą debug D3D12 przeszły arm/begin/on_draw, kopia stencil, merge i resolve,
przywracanie root tables/heaps/PSO/OM sprawdzane przez dodatkowe oryginalne drawy.
Dla 130 celów i pięciu drawów wynik ośmiu pikseli to
[1,1,1,UINT_MAX,2,130,0,0], 14 wpisów, bez flag. Sprawdza to aktualizację tego samego
NPC pomiędzy drawami, przypadek kilku pasujących NPC, zachowanie dalszego NPC
pasującego do końcowej głębi oraz stencil EQUAL ref=3 (jeden z dwóch pikseli włosów
odrzucony). Odwołania do tekstury w oryginalnych drawach nadal działały po merge.
Dodatkowo 130 NPC na tych samych ośmiu pikselach dało 1040 wpisów i UINT_MAX w każdym
pikselu, bez błędu listy. Wymuszona pojemność 8 dała flagę overflow=1 i count=12;
zero kandydatów dało zero wpisów i maskę tła. Nie było błędów debug D3D12;
po poprawieniu deskryptorów ClearUAV jedyne ostrzeżenie dotyczyło celowo innej
wartości clear niż optimized clear value w źródłowej teksturze próby.

Osobna próba arm przy 1485x835 na lokalnym GPU potwierdziła tę samą alokację
pojedynczego scratch i szacowany payload 163977144 B dla 130 oraz 300 kandydatów.
Pozycje nowych hooków sprawdzono przez offsetof vtable z Windows SDK. Rzeczywistą
funkcję MaskJson sprawdzono parserem JSON dla nowego obiektu sparse_storage.
Eksport DLL potwierdza cvdc.9/API 6 i odrzuca obce ABI, a sześć plików ZIP jest
zgodnych z Release. Wszystkie jednorazowe programy, testowe shadery i poprzedni ZIP
usunięto z build/. Nie dodano utrzymywanego zestawu testów.

Nie przeprowadzono próby tej wersji w grze ani pomiaru kosztu rzeczywistej sceny.
Po instalacji pełnej paczki wykonać kilka kolejnych F8 w dotychczasowej zatłoczonej
scenie. Sprawdzić maski i włosy, te same pary RGB/depth, statyczne rigi tylko
widocznych ID oraz log Sparse mask (flags=0, entries<=capacity). Ocenić opóźnienie
na podstawie logów żądania/zapisu i ewentualne zacięcie gry. W razie overflow ma
powstać odmowa, bez ukończonego katalogu przechwycenia, a następne F8 ma działać.


## 38. Wynik pierwszej próby 0.13.0 w grze — 2026-11-10

Przechwycenie: 2026-11-10_11-25-52_A44397F9-B8E8-4613-B6F4-C09B4D8B0192.
Kolektor 0.13.0, JSON 15, host cvdc.9/API 6, complete=true. Użytkownik ocenił
wynik wizualny jako realistyczny. W analizie porównano także podgląd RGB i maski;
nie zauważono systematycznego przesunięcia konturów. Nie jest to wyczerpujący
pomiar pokrycia każdej odległej postaci ani masek względem ground truth.

Maska: 43 kandydatów, 28 końcowych widocznych ID, 70392 piksele po DLSS.
Bezpośredni odczyt obu DDS potwierdza wszystkie etykiety/liczniki JSON. Zero
niejednoznacznych pikseli i zero odrzuceń odwzorowania post-depth. GPU kolejność,
clear, kopia sceny, pięć markerów i fence N+1 są potwierdzone. 202 replay/merge,
12 kopii stencil, 62 jawne pominięcia. Sparse pool: 28976/8388608 wpisów
(ok. 0.345%), flags=0; szacunek max payloadu 163977144 B. W tej scenie nie ma
przepełnienia ani poprzedniego problemu alokacji pełnych warstw.

Odczyt statyczny ukończony dla dokładnie 28 ID obecnych w końcowej masce; nie ma
inwentaryzacji pozostałych 15 kandydatów. Wszystkie NPC mają dostępne inwentarze,
a deklarowana liczba komponentów zgadza się z faktyczną kopią. Jest 94 bezpośrednich
powiązań: face_rig=28, root=28, deformations=28, collar=8 i hair_dangle=2.
Prowadzą do 31 wspólnych definicji; wszystkie rig_ref istnieją, rig_id odpowiadają
plikom i nie ma definicji bez referencji. To 31 definicji dla całej sceny, nie
31 rigów na każdą postać. Np. NPC 577 i 582 mają wspólny root=rig_2 i
 deformations=rig_3, a osobne face_rig=rig_1/rig_4. Powiązania sprawdzono przez
npc_id/mask_label i rzeczywiste odwołania komponentów; nie na podstawie nazw.

Wszystkie sześć grup pól każdej z 31 definicji ma status available. Liczby kości:
19 definicji po 344, 4 po 71, 4 po 181, 2 po 8 oraz po jednej z 13 i 23 kośćmi.
Sprawdzono długości tablic, rodziców (zakresy, brak cykli), skończoność wartości,
liczby tracków i kwaterniony. Maksymalne odchylenie squared norm kwaternionu
wynosi ok. 1.08e-6. Niezależna rekonstrukcja hierarchii local -> model daje błędy
maksymalne: translacja ok. 1.16e-6 jednostki silnika, kwaternion (z uwzględnieniem
równoważności q/-q) 2.94e-7, skala 2.93e-7. To mocne potwierdzenie poprawnego
odczytu struktury i konwencji transformacji referencyjnych w tej próbce.

Pozostaje 435 komponentów skin_target z jawnym skin_binding_not_resolved oraz
3118 innych bez obsługiwanego bezpośredniego pola rig. Nie traktujemy ich jako
435 brakujących definicji ani nie przypisujemy im automatycznie root. Dla każdego
widocznego NPC są odczytane root/face/deformations; to nie dowodzi pokrycia
wszystkich możliwych komponentów i zależności skinningu.

Log REDGraph 2026-11-10-11-18-22 potwierdza właściwy host i nie zawiera wpisów
error/warning/crash podczas analizy. Log kolektora z tej sesji (11-18-11) miał
w chwili sprawdzenia 0 B, więc nie służył do potwierdzenia czasu obsługi ani
kolejnych prób F8. Dostępny jest jeden ukończony capture 0.13.0; nie deklarujemy
jeszcze walidacji serii przechwyceń. Ta próba potwierdza statyczne definicje rigów
i ich powiązania z maską. Dynamiczna poza i zgodność wiązań w chwili draw nadal
pozostają poza przeprowadzoną walidacją.

Nie zmieniano kodu ani buildu; tymczasowy podgląd analityczny usunięto.

## 39. Wstępna widoczność i próbki root — 0.14.0 / cvdc.10

Zatwierdzony zakres: zwykła rozgrywka, komponent root, bez solvera twarzy,
kości ubrań i ragdolla. Żadna część obserwatora nie modyfikuje animacji.

Przebieg jednego F8:
1. Dotychczasowy pipeline zbiera tymczasowo RGB/depth/maskę i wyznacza
   postPixels>0. Te obrazy nie są publikowane.
2. Running update odczytuje tylko te NPC i rejestruje jednoznaczny, włączony
   entAnimatedComponent o nazwie root wraz z załadowanym rigem i silnymi
   uchwytami NPC/komponentu/zasobu. Brak lub wieloznaczność nie są zgadywane.
3. Pasywny hook kopiuje wynik najbardziej zewnętrznego wywołania Output Sample
   po oryginale. Kontekst jest rozwiązywany za każdym razem; cel musi być
   dokładnie zarejestrowanym komponentem. Nie zbieramy póz wszystkich kandydatów.
4. Po otrzymaniu wywołań z zarejestrowanych korzeni lub po 5 s następuje
   ponowne uzbrojenie na wątku gry. Brak Running update ma odrębny limit 6 s.
   Właściwy readback i odczyt statycznych rigów zachowują swoje limity po 5 s.
5. Przy nagrywaniu pierwszej kopii właściwej klatki zatrzymujemy obserwację
   i kopiujemy ostatnie ukończone próbki. Nie przypisujemy próbki odczytanej
   po obrazie do poprzedniej klatki. Silne uchwyty zostają do końcowego
   sprawdzenia powiązań i zwalniają się na wątku gry.
6. Końcowa maska ponownie wyznacza widoczność. JSON zapisuje próbki wyłącznie
   końcowo widocznych NPC. Osoba nowa w tej klatce zachowuje dane obrazowe,
   ale bez zgadywanej pozy. Definicje nadal pochodzą z odczytu po tej masce.

Pliki: game_collector.cpp/.hpp — hook, komponenty i własne kopie pozy;
render_collector.cpp/.hpp — przekazanie widocznych ID i końcowa weryfikacja
tego samego komponentu/zasobu; frame_readback.cpp/.hpp — snapshot przy pierwszej
kopii; capture.cpp/.hpp — dwa etapy, JSON16, atomowy zapis i pose_check.dds;
plugin.cpp — obsługa rearm w Running update. engine_250.hpp zawiera kandydacki
układ animacji obok dotychczas zweryfikowanych punktów renderera.
Nie dodajemy nowych folderów źródeł ani osobnego narzędzia Python.

Rozpoznanie metody wykorzystuje RTTI animAnimNode_Output, klasę rozmiaru 0x60,
slot 0x128, adres wykonywalny w oczekiwanym PE i kontrolę prologu. Nie wybieramy
jednego z trzech wyników skanu prologu. Brak zgodności lub wcześniejszy hook
wyłącza ten odczyt, zachowując przechwycenie obrazów z jawnym statusem.
Kandydackie ABI/kontekst opisuje pierwotne rozpoznanie w
[Advanced Pose](https://github.com/ObiOneStenobi/CP77AdvancedPoseMod/blob/main/src/Game/AnimGraphHook.cpp).
Nie kopiujemy jego mechanizmu edycji pozy i nie wymagamy instalacji tego moda.
Samo zgodne PE/prolog nie potwierdza układu bufora pozy w grze 2.5.

Walidacja kopii: licznik kości i licznik rigu muszą odpowiadać odczytanemu
rigowi; limity kopii korzystają z istniejącego budżetu 64 MiB i int16 rodziców.
Zachowujemy pełne QsTransforms, sprawdzamy finitywność i normę kwaternionów,
ponownie sprawdzamy nagłówek i kontekst. Nie obcinamy dodatkowych transformacji
ani nie remapujemy LOD. Trajectory jest osobnym polem. Obserwowany world transform
komponentu służy wyłącznie do diagnostyki, bez ponownego stosowania trajectory.

capture.json 16: npcs[].dynamic_pose wiąże npc_id z component_id oraz końcowym
rig_id/rig_ref tylko po zgodności rzeczywistych, przypiętych obiektów.
Próbki mają sample_id, QPC początku/końca, wiek przy cutoff, dwa odczyty licznika
silnika, liczniki nagłówka, transforms_local, trajectory i world transform.
pose_observation zawiera klatkę wstępną/końcową, cutoff przed nagraniem kopii,
statystyki i ścieżkę nakładki. Końcowe definicje rigów mogą mieć inne numery niż
w próbie wstępnej. Nie łączymy ich według numeru lub liczby kości.

pose_check.dds pokazuje cyjanowe segmenty na kopii RGB po DLSS. Uwzględnia
hierarchię i skale transformacji, bez zgadywania brakujących rodziców. Nie
odrzuca kości zasłoniętych, aby można było ocenić cały szkielet. Plik jest
opcjonalny; brak danych daje null i status w JSON. Wchodzi do budżetu miejsca
oraz whitelisty bezpiecznego sprzątania przerwanego zapisu.

Granica tego etapu: QPC i licznik silnika są obserwacjami CPU, nie tokenem
konsumpcji palety przez renderer. bone_order_verified, world_binding_verified
oraz render_consumption_verified są false. Wynik grafu może różnić się od
końcowego skinningu po IK/fizyce/innych modach. Obraz kontrolny służy walidacji,
nie dowodzi ground truth. Nie zapisujemy pozy referencyjnej jako dynamicznej.

Weryfikacja w grze do wykonania: kilka F8 w spokojnej scenie i podczas ruchu;
sprawdzić kolejne zapisy, pose_observation, statusy/counts próbek, powiązania
komponentów i cyjanowe szkielety. Nowe osoby w końcowym kadrze nie mogą zniknąć
z maski z powodu braku próbki. Wyników runtime nie potwierdza sama kompilacja.

Weryfikacja lokalna 0.14.0: kompilacja Release i Debug przez solucję VS.
Jednorazowe uruchomienie rzeczywistego serializatora i nakładki na kontrolowanych
kopiach danych sprawdziło dwa NPC ze wspólną definicją, osobne component_id,
nowego NPC bez pozy, odmowę rig_id przy niezgodnym zasobie oraz metadane wieku
próbki. Sprawdzono też, że pose_check.dds wchodzi do sprzątania wyłącznie
rozpoznanego pending tree, a obcy plik wstrzymuje całe usuwanie. Nie uruchamiano
hooka animacji ani właściwej rozgrywki w tym sprawdzeniu. Pomocniczy projekt
weryfikacyjny usunięto; nie dodano utrzymywanego zestawu testów.

## 40. Pełny zapis stosu i jawne mapowanie — 0.15.0 / cvdc.11

Próba 2026-11-10 18:58:41, host frame 23175: dwa widoczne ID 379/380,
po trzy wywołania Sample każdego root. NPC 379 miał 71/71 transformacji,
szkielet wizualnie odpowiadał pochylonej postaci na pierwszym planie. NPC 380
miał rig 71 i stos 73; kontrola 0.14.0 odrzuciła całą próbkę. Oba komponenty
i zasoby rigu były zgodne. Stary JSON nie zawiera treści dodatkowych wpisów.

Zatwierdzono pełny zapis do zbadania tych dwóch transformacji. Istniejące
pliki game_collector.cpp/.hpp obsługują kopię i mapowanie, capture.cpp zapis
JSON17/nakładkę, engine_250.hpp wspólne offsety; CMake/UPSTREAM określają wydanie.
Brak nowych folderów źródeł, dodatkowego narzędzia lub osobnej instalacji.

Kopia przy tym samym Sample:
- cały zadeklarowany stos QsTransforms, bez redukcji do rigBoneCount;
- podział nagłówka na rig, static_extra, dynamic_extra, total;
- niezależne liczniki runtime metadata, hashe nazw, int16 rodziców i dostępne
  referencje LS całego deklarowanego zakresu metadanych;
- osobne statusy kopii, referencji i mapowania. Metadane o innym rozmiarze
  zostają diagnostycznie zapisane z przyczyną; nie są używane do mapowania.

Suma liczników musi zgadzać się z zakresem, kopia ma limit int16 i wspólny
budżet obserwacji 64 MiB. Nagłówki/wskaźniki i tablice nazw/rodziców są ponownie
czytane. Badane są zakresy rodziców/cykle. NaN/Inf w skopiowanych danych
stają się null ze statusem, bez generowania niepoprawnego JSON. Nie zapisujemy
adresów ani nieoznaczonych bloków pamięci. CName rozwiązujemy z hashy dopiero
na wątku gry podczas końcowego odczytu rigów. Writer otrzymuje własne kopie.

Mapowanie: każda kość przypiętego rigu musi mieć jedną, niepustą i jednoznaczną
nazwę w metadanych stosu. Indeksy rodziców muszą odpowiadać hierarchii rigu
po zastosowaniu mapowania. Transformacje mapowanych kości muszą być poprawne.
Przed rysowaniem sprawdzamy ponownie nazwę/hierarchię końcowej definicji i ten
sam komponent/zasób. Nie zakładamy, że kość i oznacza transformację i.
Dodatkowe wpisy mogą pozostać poza mapowaniem, ale są zapisane w całości.

JSON17: transforms_local zawiera pełny stos. runtime_stack zawiera
header_partitions, metadata_partitions, names, parent_indices,
reference_transforms_local, rig_mapping_status, mapping_matches_final_rig,
rig_bone_to_transform oraz unmapped_transform_indices. Nazwy dodatkowych
wpisów i ich rodzice są obserwacją; ich przeznaczenia nie zgadujemy z liczby.
Brak mapowania daje null, zachowując skopiowane dane do analizy. Nowe linie
Root stack NPC w logu podają zakresy, liczbę kopii oraz przyczynę pominięcia.

Nakładka rysuje tylko potwierdzone kości rigu. Nie dokleja pomocniczych
transformacji jako kości ciała. Zachowujemy źródłowe RGB/depth/maski, oddzielny
pose_check.dds, przebieg wstępny F8 i dotychczasowe ograniczenia synchronizacji.

Próba w grze do wykonania: ta sama scena z dwiema osobami, kilka F8 podczas
spoczynku/ruchu. Sprawdzić pełne 73 wpisy NPC 380, ich nazwy/rodziców,
partycje licznika i mapowanie 71 kości. Ocenić oba szkielety. Sama kompilacja
ani kontrolowany przykład nie potwierdzają jeszcze tych danych w runtime gry.

Weryfikacja lokalna 0.15.0: Release i Debug zbudowane przez solucję VS.
Jednorazowy przykład uruchamiał rzeczywiste MapPoseToRig, MakePoseOverlay
oraz serializację JSON17: 71 kości w stosie 73, z dodatkami na początku i w
środku. Wynik zachował wszystkie wpisy, mapował właściwe 71 indeksów i rysował
dwa szkielety (140 segmentów). Duplikat nazwy, niezgodny rodzic, brak metadanych
lub zmieniona końcowa definicja blokowały mapowanie/nakładkę. Pełny stos
pozostawał w JSON przy odmowie; NaN był poprawnym null. To kontrolowane dane,
nie odczyt animacji z gry. ZIP sprawdzono: 6 plików, zgodność z Release i
cvdc.11/API6, bez konfiguracji użytkownika/PDB. Pomocniczy projekt usunięto.

## 41. Próba pełnego stosu w grze — 2026-11-11

Przeanalizowano cztery ukończone capture 0.15.0 / JSON17 / cvdc.11:
11:35:56 (frame 99431), 11:35:58 (99606), 11:36:05 (100140) oraz
11:36:08 (100335). We wszystkich końcowa maska zawiera dwóch NPC, 784/786.
Każdy ma 73 skopiowane transformacje, 73 nazwy/rodziców, dostępne referencje
LS i jawne mapowanie 71 kości. Niezależnie porównano hashe i rodziców przez
mapowanie z końcowymi plikami rigów: osiem zgodnych wyników, zgodność
komponentu/zasobu potwierdzona przez dane kolektora, definicje odczytane do końca.

Wszystkie układy mają rig=71, static_extra=2, dynamic_extra=0, total=73.
Indeksy 71 i 72 mają nazwy syncTrajectory i syncTrajectory1, rodzica -1,
jednostkowe rotacje/skale oraz małe, zmienne translacje. Nie należą do 71
kości definicji root. W tych próbach zweryfikowane mapowanie daje i→i dla
0..70; jest to wynik porównania nazw i rodziców, nie założenie algorytmu.
Nazwy sugerują pomocniczą synchronizację trajektorii; dokładny konsument,
znaczenie translation.W i reguła działania pozostają niepotwierdzone.
Nie przedstawiamy tych wpisów jako kości ciała ani nie usuwamy ich z zapisu.

Obejrzano wszystkie pose_check.dds i zbliżenie ostatniego. Obie siedzące
postacie mają szkielety wizualnie dopasowane do tułowia, kończyn i dłoni,
przy różnych ustawieniach kamery. Pierwsze trzy nakładki mają 140 segmentów,
ostatnia 136. Niezależna rekonstrukcja/projekcja potwierdziła, że cztery
pominięte krawędzie należą do stóp NPC 784 wychodzących poza dolną granicę
kadru (LeftFoot, LeftHeel, LeftToeBase, RightToeBase), a nie do brakującej pozy.

Wiek ukończonych próbek przed cutoff CPU wynosi 4.468–5.943 ms. To nie jest
pomiar opóźnienia względem konsumpcji palety przez renderer. Próba potwierdza
odczyt, powiązania i wizualne dopasowanie tych dwóch NPC; nie dowodzi dokładnej
synchronizacji podczas szybkiego ruchu, końcowego IK/fizyki ani innych rigów.

Najnowsze logi sesji 11:30:47/11:30:57 miały po 0 bajtów podczas analizy.
Wnioski opierają się na czterech ukończonych capture.json, ich rigach i obrazach;
nie deklarujemy braku błędów sesji na podstawie pustych logów. Podglądy robocze
usunięto. W tym kroku nie zmieniano kodu ani paczki moda.

## 42. Kolejne sceny i ruch — 2026-11-11 12:29

Przeanalizowano cztery kolejne capture 0.15.0/JSON17/cvdc.11:
- 12:29:17, frame 609943: 3 widoczne NPC, 3 szkielety, 210 segmentów;
- 12:29:20, frame 610190: 5 widocznych NPC, 2 szkielety, 140 segmentów;
- 12:29:29, frame 610810: 5 widocznych NPC, 5 szkieletów, 284 segmenty;
- 12:29:32, frame 611022: 4 widoczne NPC, 4 szkielety, 280 segmentów.

Użytkownik potwierdził ruch na dwóch ostatnich obrazach. Obejrzano wszystkie
nakładki: widoczne gesty rąk, tułów i nogi są wizualnie zgodne ze szkieletami,
bez wyraźnego rozjechania w tych próbach. We wszystkich 9 próbkach dwóch
ostatnich obrazów mapowanie 71 nazw/rodziców i zgodność końcowego rigu są
poprawne. Cztery wspólne NPC między tymi klatkami mają zmiany lokalnej rotacji
większe od 1 stopnia w odpowiednio 57, 60, 27 i 57 kościach (maksymalne zmiany
85.7, 59.5, 114.1 i 59.4 stopnia). To potwierdza odczyt zmiennej animacji,
a nie stałej reference pose. Wiek próbek przed cutoff CPU: 6.695–7.260 ms.
Nie jest to pomiar błędu synchronizacji względem renderera ani dokładności
pikselowej; konsumpcja palety i końcowe IK/fizyka pozostają niepotwierdzone.

Odrębne ograniczenie z 12:29:20: NPC 10485, 10839, 10956 mają po
249–386 pikseli maski i pełny stos 28 transformacji: rig=27, static_extra=1,
dynamic_extra=0, z dodatkiem perception. Metadane są dostępne. Wszystkie 27
hashy nazw i 27 relacji rodziców odpowiadają podzbiorowi końcowego rigu 71
kości; cały bufor został zachowany. To nie jest przypadek 71/73 ani brak
odczytu komponentu. Aktualny mapper wymaga pełnej liczby 71 i odmawia mapowania
ze statusem rig_count_or_parent_definition_mismatch. Redukcja jest zgodna
z wariantem animacji o mniejszej liczbie kości; konkretnego poziomu LOD nie
zapisano, więc nie deklarujemy jego numeru ani przyczyny wyboru.

Możliwy kolejny zakres do uzgodnienia: jawne częściowe mapowanie dostępnych
27 kości, z zachowaniem braków dla pozostałych 44, bez uzupełniania reference
pose i bez zgadywania indeksów. W tym kroku nie zmieniano implementacji ani
paczki. Najnowsze logi sesji nadal miały 0 bajtów; wnioski pochodzą z JSON,
rigów i obrazów. Podgląd roboczy usunięto.

## 43. Częściowy szkielet z jawnymi brakami — 0.16.0

Zatwierdzony zakres: obsługa zredukowanych próbek takich jak 27 kości +
perception przy definicji 71, bez uzupełniania pozostałych 44. Zmiany dotyczą
istniejących game_collector.cpp/.hpp (mapowanie) i capture.cpp (JSON/nakładka),
wersji CMake oraz dokumentacji. REDGraph pozostaje cvdc.11 bez zmian źródeł/ABI.

Mapper nadal sprawdza unikalność hashy, pełne metadane oraz relacje rodziców.
Każda zadeklarowana kość w części rigu stosu musi mieć odpowiednik w definicji.
Pomocnicze wpisy za zakresem rig nie są wybierane jako kości ciała. Kość
nieobecna w próbce ma UINT32_MAX w domenie indeksów pełnego rigu; pozostałe
indeksy wynikają z nazw. Dostępne dziecko musi mieć dostępnego, rzeczywistego
rodzica i zgodny indeks rodzica w metadanych. Nie łączymy przez pominiętych
przodków i nie zastępujemy ich reference pose, IK ani interpolacją.
Niepoprawna hierarchia/niejednoznaczna nazwa odrzuca mapowanie, zachowując
pełne poprawnie skopiowane dane diagnostyczne.

JSON18 w dynamic_pose.runtime_stack:
- rig_bone_to_transform: pełna długość definicji, np. 71, z 27 indeksami i
  44 wartościami null; brak poprawnego mapowania nadal oznacza null całego pola;
- rig_bone_status: równoległe available_in_sample/unavailable_in_sample;
- available_rig_bones i unavailable_rig_bones: liczniki, np. 27 i 44;
- rig_mapping_status odróżnia poprawne mapowanie częściowe od pełnego.

Przed nakładką ponownie sprawdzamy nazwę/rodzica z końcowym rigem i tożsamość
komponentu/zasobu. Macierze powstają tylko dla dostępnych kości; brakujące
pozycje nie są projektowane. Rysujemy krawędź tylko dla dostępnego dziecka
i rodzica. Źródłowe obrazy, maski i cały stos 28/71/73 pozostają bez zmian.
Log mapped podaje liczbę dostępnych kości, a nie długość domeny mapowania.

Próba w grze do wykonania: scena podobna do 12:29:20, z dalekimi postaciami;
sprawdzić ich częściowe szkielety, 27/44 w JSON i kolejne F8, a następnie scenę
z bliskimi/ruszającymi się NPC dla zachowania pełnego mapowania. Nadal nie
przedstawiamy tej nakładki jako dowodu dokładnej synchronizacji z rendererem.

Weryfikacja lokalna: rzeczywisty mapper/serializator/nakładka odtworzyły osiem
zapisanych capture z 2026-11-11, łącznie 25 próbek. Trzy próbki 27+1 uzyskały
27 indeksów i 44 null/status; perception pozostało poza mapowaniem. Nakładka
12:29:20 zmieniła się z 2/140 na 5 szkieletów/218 segmentów. Obejrzano wynik
ponownego renderowania. W pozostałych siedmiu capture liczby szkieletów i
segmentów pozostały identyczne. Zmieniony rodzic w każdej próbce skutkował
odmową mapowania. JSON18 poprawnie się parsuje, liczniki/statusy/null są zgodne.
To odtworzenie wcześniej zapisanych kopii danych, nie nowa próba runtime moda.
Release/Debug zbudowane przez VS, ZIP sprawdzony: oba DLL i licencje/manifest,
6 plików zgodnych z Release. Pomocniczy projekt i stara paczka zostały usunięte.

## 44. Dalsze próby wykonane na 0.15.0 — 2026-11-11 12:42

Siedem nowych przechwyceń 12:42:14–12:42:35 ma plugin_version=0.15.0,
schema_version=17. Nie weryfikują poprawki częściowych szkieletów z 0.16.0.
W 12:42:27: 7 widocznych NPC, 2 szkielety. Pięć próbek z rig=27 i total=27/28
zachowuje pełne dane, ale stary mapper odmawia ze statusem
rig_count_or_parent_definition_mismatch. Log potwierdza mapped=0 dla tych ID.

W tym samym capture NPC 25929 ma rig=71, static_extra=2, total=73:
73 transformacje/nazwy/rodziców są zapisane, 71 kości mapuje się poprawnie.
Dodatki: indeks 71 syncTrajectory (rodzic -1) oraz 72 perception (rodzic 0).
To inny zestaw niż syncTrajectory/syncTrajectory1 z prób 11:35. Nie ustalamy
stałej listy dodatków ani ich semantyki na podstawie samej liczby. Pozostałe
nowe przechwycenia obejmują też pełne stosy 71 i 72; liczby kopii zgadzają
się z deklarowanymi zakresami.

Logi sesji 11:30 zostały już zapisane na dysku. Kolektor nie ma wpisów error
ani warning; REDGraph ma warning z 11:36:17 o limicie 4096 zgłaszanych mesh
proxies. Wpływ tego odrębnego ograniczenia na pokrycie wymaga sprawdzenia;
nie jest to przyczyna powyższej jawnej odmowy mapowania 27/71.
Kolejna próba częściowych szkieletów musi pochodzić z 0.16.0 / JSON18.
W tym kroku nie zmieniano implementacji ani paczki.

## 45. Pierwsza próba 0.16.0 — 2026-11-11 12:48–12:49

Zweryfikowano pięć ukończonych capture z plugin_version=0.16.0, schema_version=18:
12:48:58 (2 NPC), 12:49:04 (2), 12:49:09 (2), 12:49:14 (1), 12:49:23 (6).
Każda nakładka zawiera tyle szkieletów, ile wynosi liczba NPC w końcowej masce.
Obejrzano wszystkie pose_check.dds. Pełne szkielety wizualnie odpowiadają
postaciom w różnych pozach; diagnostyka nadal rysuje kości także za przeszkodami.

Niezależne sprawdzenie 13 próbek: zgodne nazwy/rodzice z końcowymi definicjami,
zgodność komponentu/zasobu raportowana przez kolektor, poprawne statusy JSON18.
W każdej próbce dostępnych jest 71 kości, niedostępnych 0, wszystkie statusy
available_in_sample. Osiem pełnych stosów ma 71 transformacji, cztery 72,
a jeden 73. Zakresy skopiowanych transformacji/nazw/rodziców są zgodne z total.
NPC 792 w 12:49:04 ma 73 wpisy: dodatki syncTrajectory i perception.
Pozostałe stosy 72 zawierają perception lub syncTrajectory, bez ucinania.

W tych pięciu capture NIE występuje rig=27 ani mapa z 44 null. Próba potwierdza
zachowanie pełnych mapowań i stosów 71/72/73 w 0.16.0, ale nie potwierdza
jeszcze ścieżki częściowego szkieletu w runtime. Jej dotychczasową weryfikacją
pozostaje odtworzenie zapisanych próbek opisane w sekcji 43. Do próby potrzebna
jest scena z rzeczywiście zredukowanymi próbami, np. dalekimi NPC jak 12:29:20.

Log kolektora sesji 12:47:12 bez error/warning. REDGraph ponownie zgłosił limit
4096 proxy (12:49:00); wpływ na pokrycie pozostaje odrębnym otwartym tematem.
Nie zmieniano implementacji/paczki; podgląd roboczy usunięto.

## 46. Częściowe szkielety potwierdzone w danych z gry — 2026-11-11

Przeanalizowano trzy nowe, ukończone przechwycenia 0.16.0 / JSON18:
- 12:55:05: 6 widocznych NPC i 6 szkieletów; 4 częściowe oraz 2 pełne;
- 12:56:05: 3 widoczne NPC i 3 częściowe szkielety;
- 12:56:36: 1 widoczny NPC i 1 częściowy szkielet.

Osiem częściowych próbek ma dostępne 27 kości z definicji 71. Niezależnie
sprawdzono każdą pozycję mapowania i statusu: długość 71, dokładnie 27 indeksów
ze statusem available_in_sample oraz 44 null/unavailable_in_sample.
Liczniki available_rig_bones=27 i unavailable_rig_bones=44 zgadzają się
z tablicami. Każdy dostępny hash nazwy i indeks rodzica zgadza się z końcową
definicją. Wszystkie mapping_matches_final_rig i zgodności komponentu/zasobu
są true. Nie ma uzupełnienia brakujących kości transformacjami referencyjnymi.

Cztery stosy częściowe zawierają 27 wpisów bez dodatków. Cztery pozostałe
mają 28 wpisów: 27 kości i niezmapowany perception albo syncTrajectory.
Zakresy transformacji/nazw/rodziców zgadzają się z zadeklarowanymi total.
Dwie pełne próbki pierwszego capture zachowują 71 dostępnych kości i stosy
72 transformacji, bez braków.

Obejrzano zbliżenia nakładek wszystkich ośmiu częściowych próbek. Szkielety
są rysowane; postacie są odległe i często zasłonięte. Przy zaledwie 36–939
pikselach maski nie deklarujemy dokładności anatomicznej ani pikselowej;
nakładka zgodnie z założeniem pokazuje też dostępne kości za przeszkodami.
Wynik potwierdza ścieżkę częściowego mapowania i jawnych braków w runtime,
nie dowodzi końcowej konsumpcji palety/IK/fizyki przez renderer.

Log kolektora bez error/warning; ostrzeżenie REDGraph o 4096 proxy pozostaje
wcześniejszym, odrębnym ograniczeniem pokrycia. Nie zmieniano kodu ani paczki.
Podgląd roboczy usunięto.

## 47. Obserwacja skinningu i kontrola po DLSS — 0.17.0 / cvdc.12

Zatwierdzony kierunek: odczyt bliżej danych używanych przy rysowaniu oraz
porównanie przede wszystkim z RGB i maską po DLSS, szczególnie w ruchu.
Zmiany mieszczą się w istniejących plikach; bez nowych narzędzi, klas i testów.

Statyczne rozpoznanie lokalnego EXE 2.5 (timestamp 0x6ad55daf, image 0x581b000):
- 0x325706 wywołuje 0x2983c8 z ISkinTargetComponent i runtime bindingiem +0x1a8;
- UpdateSkinning wywołuje mapowanie palety przez vtable +0x28, potem wypełnia
  otrzymany bufor przez 0x2982dc → 0x298f4c;
- CRenderSkinningData ma vtable 0x305ca08, mapowanie 0x298860; alokacja ma
  48 bajtów na wpis. Mapowanie grupy zero pochodzi z 0x2987e4: początek w
  dolnych 10 bitach, liczba wpisów od bitu 21;
- rekord bindingu ma 12 bajtów. Packed: source bits 0..10, inverse-bind 11..21,
  destination 22..31. Byte +4 określa aktywność, +8 jest używany w bounds;
- wejściowa poza ma span QsTransform pod +0x38/+0x40. Nazwy docelowej siatki
  odczytujemy tylko po równości binding[0] z CMesh.boneRigMatrices.data;
- wpis rendererowej tablicy proxy zawiera skin object pod +8 (0x49bc60).
  Append zapisuje jego bieżącą kopię i transformację proxy. Funkcja 0x1b2378
  potwierdza układ transformacji proxy: trzy wiersze float3 + fixed32 / 131072.

To są ustalenia z pliku wykonywalnego, a nie potwierdzenie runtime. Hooki
sprawdzają PE, prologi, call site Update i slot Map. Błąd podłączenia wyłącza
obserwację skinningu, zachowując przechwytywanie obrazów/masek. Callback
oryginalnej funkcji zawsze wykonuje się raz; nie zmieniamy pozy ani grafu.

Po wstępnej masce obserwowane są wyłącznie przypięte NPC z widocznymi pikselami.
Po oryginalnym Update kopiujemy nazwane wejściowe pozycje modelowe oraz wynikowe
macierze CPU palety. Wpisy bez żywej pozy źródłowej nie są uzupełniane referencją.
Przy append kopia przechodzi przez konkretny batch/range do callbacku draw.
Klient otrzymuje tylko dane należące do tej kopii, nie późniejszy odczyt proxy.
Kolektor zachowuje tylko główny widok i ten sam node sceny co przebieg maski.
Po odczycie końcowej maski writer zapisuje próbki tylko końcowo widocznych ID.
Statusy ujawniają brak układu/bindingu oraz konflikt world między drawami.
Bufory mają limit 64 MiB; przepełnienie odrzuca capture, bez publikacji plików.

JSON19 dodaje skinning_observation: NPC/mask_label, component_id, mesh_hash,
owner_generation, sequence/watch_epoch, QPC, obserwowany licznik silnika,
draw_host_frame/draw_id/view, proxy world 3x4, mapowanie source/mesh/palette,
nazwane pozycje model/world, projekcję po DLSS, etykietę maski w punkcie oraz
CPU_palette_float12. To dane typowane, bez adresów ani zrzutów pamięci.
Pełny dotychczasowy stos grafu pozostaje w npcs[].dynamic_pose jako porównanie.

pose_check.dds powstaje na kopii post_dlss/rgb.dds: biały kontur pokazuje
post_dlss/npc_mask.dds, cyjanowe linie obserwację skinningu, pomarańczowe jawny
fallback grafu. Hierarchia pochodzi z istniejącej definicji root; nazwy są
łączone dokładnym hashem. Konflikt pozycji tej samej nazwy między siatkami lub
wersjami (>1 mm na osi, tolerancja spójności kopii, nie próg synchronizacji)
wyklucza kość. Nie uśredniamy, nie interpolujemy i nie mieszamy źródeł kości.
Zielony punkt trafia w własną etykietę, fioletowy poza nią. Liczniki są w JSON
i logu. Nie są miarą widoczności stawu ani dowodem synchronizacji: staw może
leżeć wewnątrz zasłoniętej geometrii. Przy braku szkieletu kontur nadal powstaje.

Ograniczenie pozostaje jawne: snapshot CPU przy append nie jest tokenem wersji
palety faktycznie odczytanej przez GPU. gpu_palette_consumption_verified=false;
root_skin_source_verified=false. Nie prześledzono jeszcze całego przekazania
alokacji do wiązania bufora w draw. Nowa nakładka służy ocenie zgodności
zaobserwowanych danych skinningu z obrazem po DLSS, nie kończy tego dowodu.

Próba użytkownika: zainstalować oba DLL z 0.17.0, wykonać kilka kolejnych F8
w spokojnej scenie oraz podczas ruchu NPC i kamery, pozostawiając DLSS/FG.
Sprawdzić kolory źródeł, położenie szkieletów wobec RGB i białego konturu;
przesłać capture.json, pose_check.dds i oba logi. Kryterium postępu: realne
próbki ze skinnera i spójne nazwane pozycje w ruchu, nie sam komunikat attach.
W tej zmianie nie wykonywano próby w grze i nie oznaczono zgodności GPU jako
potwierdzonej. Weryfikacja lokalna: Release i Debug z rozwiązania Visual Studio
zbudowane poprawnie; wyłącznie dotychczasowe warningi C4996 upstream u8path.
ZIP ma 6 plików, oba DLL Windows x64 identyczne z wynikami Release oraz
manifest cvdc.12 / ABI2 / mask6 / skinning1. Nie zawiera INI, logów ani PDB.
Usunięto poprzedni ZIP 0.16.0. Nie dodano plików tymczasowych ani testów.

## 48. Próba 0.17.0 — skinning zablokowany na inverse-bind — 2026-11-11

Sprawdzono siedem capture 14:18:11–14:19:01: plugin 0.17.0, JSON19,
host cvdc.12 / ABI2. Przeanalizowano logi sesji 14:10:40 i obejrzano wszystkie
pose_check.dds oraz zbliżenia pojedynczego NPC i scen z ruchem.

Hooki Update/Map są podłączone i wykonują obserwację. Wszystkie 380 zapisanych
rekordów skinningu ma status_code=2, validation_stage=3 i pustą tablicę bones.
Każdy rekord zgadza się z końcowym component_id. Przechodzą etapy rozpoznania
mapowania palety i tablic załadowanej siatki, ale kontrola powiązania inverse-bind
nie przechodzi ani razu. Etap 3 sprawdza odczyt tablicy bindingu, równość jej
adresu z CMesh.boneRigMatrices.data oraz zgodność liczników. Zapis 0.17.0 nie
rozdziela tych przyczyn, więc nie dowodzi konkretnie różnicy adresów lub liczby
elementów. Nie wolno usuwać tej kontroli i przypisywać nazw według indeksu.

We wszystkich capture skinning_skeletons=0 i incomplete=true. Nakładki zawierają
wyłącznie pomarańczowy graph_fallback: kolejno 6/6, 9/9, 8/8, 1/1, 13/14,
7/8 i 7/8 szkieletów względem widocznych ID. Trzy braki (NPC 1169, 1417, 1422)
mają dynamic_pose=null / not_preselected_or_no_supported_root, bez zgadywania
pozy. W sumie to 51 szkieletów na 54 przypadki widoczności, nie 54 różne osoby.

Kontrola wizualna: szkielety grafu w większości odpowiadają postaciom i białym
konturom maski po DLSS, również w scenach ruchu; widoczne są rozbieżności
kończyn i odcinki wykraczające poza sylwetki. W kontrolnym 14:18:46 (NPC824)
67 z 71 projektowanych punktów trafia we własną etykietę. Zasłanianie przez
innych NPC wpływa na liczniki (np. 14:18:11 NPC924: 1 własna / 62 inne / 8 tło),
więc nie interpretujemy ich jako dokładności ani dowodu złej synchronizacji.

Siedem kolejnych zapisów zakończonych, oba logi bez warning/error. Nowa ścieżka
skinningu nadal NIE dostarcza kości ani palety do nakładki. Dopasowanie grafu
nie weryfikuje tej ścieżki ani synchronizacji GPU. Następny problem do rozwiązania
to rzeczywiste powiązanie runtime bindingu z tablicą inverse-bind siatki;
dotychczasowy warunek tożsamości nie został potwierdzony przez próbę.
Nie zmieniano implementacji ani paczki. Podglądy robocze usunięto.

## 49. Pochodzenie runtime inverse-bind — wyjaśnienie etapu 3 — 2026-11-11

Rozpoznanie bez zmiany implementacji. W lokalnym EXE 2.5 prześledzono
budowanie bindingu, jego użycie w UpdateSkinning i odczyt źródłowego CMesh.
Gra nie była uruchomiona; nie wykonano nowego odczytu jej pamięci.

Ustalona przyczyna: 0.17.0 wymaga boundInverse==CMesh.boneRigMatrices.data.
Runtime binding ma WŁASNĄ alokację macierzy, wypełnianą kopią. Przy niepustych
tablicach ich adresy nie powinny być tożsame. Warunek równości adresów jest
błędnym kryterium powiązania i wyjaśnia zatrzymanie wszystkich 380 obserwacji
na etapie 3. Z powodu short-circuit późniejszy warunek licznika może w ogóle
nie być wykonywany. Same JSON19 nie przechowują wartości obu adresów/liczników;
przyczynę ustalono z rzeczywistej ścieżki tworzenia, nie z domysłu o kopii.

Łańcuch dowodów statycznych (RVA, baza obrazu 0x140000000):
- vtable SkinnedMeshComponent 0x3031250, slot +0x2c0 → 0x325ed4;
  ta funkcja tworzy binding przez 0x716254 i przypisuje wynik do component+0x1a8;
- 0x325db4 tworzy widok CMesh: nazwy z +0x80/+0x8c, macierze +0x90/+0x9c
  o kroku 64 B, boneVertexEpsilons +0xa0/+0xac i lodBoneMask +0xb0/+0xbc;
- 0x716254 alokuje nowy obiekt bindingu 0x58 B. Pod 0x716339 wywołuje
  0x716ca0, które ustawia liczbę jego macierzy i zapewnia osobną alokację
  elementów 64 B przez 0x716d58 → 0x270174;
- pętla 0x7163d1–0x716402 kopiuje po cztery float4 z wybranego źródła do
  binding[0]. Nie przypisuje oryginalnego wskaźnika CMesh. W zwykłym wywołaniu
  0x325f7a span override jest pusty, więc źródłem jest widok boneRigMatrices;
- ta sama funkcja buduje rekordy z nazw: 0x716467 → 0x7167e4 wyszukuje
  CName w źródłowej liście kości. Bity 0..10 są indeksem znalezionej pozy,
  11..21 indeksem kości/macierzy siatki, 22..31 miejscem w palecie. Dalsze
  grupy LOD mogą wybierać podzbiory; kolejności palety nie wolno uznać za i→i;
- 0x325648 przekazuje binding z component+0x1a8 do UpdateSkinning (0x325706).
  To ten sam obiekt, którego kopia macierzy jest odczytywana przez 0x298f4c.

Istnieje rzeczywista identyfikacja źródła bez równości adresów tablic:
0x716888 przekazuje załadowany meshHandle (+0x200) do 0x7168c8. Powstaje
24-bajtowy obiekt pomocniczy: słaba referencja CMesh oraz
64-bitowy fingerprint pod +0x10. 0x716a8b–0x716af7 liczy go po nazwach,
macierzach, epsilonach i masce LOD. Funkcja 0x49dcac to FNV-1a 64
(offset basis 0xcbf29ce484222325, prime 0x100000001b3).
Konstruktor bindingu zapisuje fingerprint holdera pod +0x50, a wartość
z pola +0x30 kontekstu źródłowej pozy pod +0x48. Silnik sprawdza obie wartości
w 0x325f98 przed ponownym użyciem bindingu. Nie przypisujemy drugiej wartości
znaczenia tokenu renderera ani potwierdzenia konsumpcji przez GPU.

Znaleziono również ścieżkę 0xc0a030 → 0x716254 ze spanem macierzy override
component+0x2f8, count+0x304. Konstruktor może więc kopiować inną, świadomie
podaną tablicę. Sam brak zgodności z bazowym CMesh nie dowodzi uszkodzenia;
jednocześnie nie wolno z tego powodu uznać dowolnej tablicy za zgodną.

Proponowana następna poprawka, jeszcze NIE wdrożona: kontrolować źródłowy
zasób przez referencję holdera, znaczniki ważności używane przez silnik,
liczbę i pełną zawartość skopiowanych macierzy wybranego źródła, a następnie
rzeczywiste rekordy source/mesh/palette. Fingerprint nie zastępuje referencji
zasobu i porównania danych. Wariant override wymaga osobnego rozpoznania źródła
lub jawnej odmowy. Rozdzielić przyczyny odmowy w metadanych, zachować granice
kopii i ponowną kontrolę stabilności. Nie usuwać kontroli bez zastąpienia jej
kontrolą pochodzenia i zawartości. AGENTS.md nadal opisuje warunek aktualnego
buildu 0.17.0; przy uzgodnionym wdrożeniu trzeba go dostosować do tego ustalenia.

W tym kroku zmieniono wyłącznie opis rozpoznania. DLL/ZIP i walidacja 0.17.0
pozostają bez zmian. Nowe próbki z gry będą potrzebne do sprawdzenia poprawki,
ale do stwierdzenia błędu równości adresów nie jest potrzebna kolejna próba F8.

## 50. Kontrola źródła runtime bindingu — 0.18.0

Wdrożono poprawkę uzgodnioną po rozpoznaniu w §49. Równość adresów
CMesh.boneRigMatrices i prywatnej tablicy bindingu nie jest wymagana.
Rozpoznana ścieżka zwykłej siatki wymaga zgodnego holdera zasobu, bieżącego
bindingu komponentu, obu znaczników ważności silnika, zgodnego fingerprintu
FNV-1a oraz wszystkich bajtów macierzy skopiowanych w kolejności źródłowej.
Końcowa kontrola ponawia odczyt tożsamości, znaczników i pełnych danych źródła.
Stałe metod zostały zapisane w engine_250.hpp; nie wywołujemy konstruktorów,
Load ani Resolve zasobów. Kopie robocze korzystają ze wspólnego limitu 64 MiB.

Warianty override/innego konstruktora są jawnie niedostępne. Nie zgadujemy
źródła macierzy dla morph. Pozostałe odmowy mają osobne przyczyny, w tym
zmianę źródła, niezgodną kopię i nieaktualne tokeny. JSON20 udostępnia
skinning_observation.samples[].binding_reason, binding_checks oraz
source_matrix_count/binding_matrix_count. Opisy bitów są w binding_check_bits.
Brak kości nie jest uzupełniany referencją. Mapowanie źródło/siatka/paleta,
kopia palety, powiązanie przez append/draw i oddzielny fallback grafu pozostają.

Collector 0.18.0, host 0.6.0+cvdc.13, skinning API 2; pozostałe API bez zmiany.
Kompilacja i weryfikacja paczki nie zastępują próby runtime. Oczekujemy nowych
F8 z NPC nieruchomymi i w ruchu: dostępnych próbek skinningu, jawnych odmów
oraz porównania cyjanowych linii z RGB i maską po DLSS. Nadal nie deklarujemy
GPU palette consumption ani dokładnej rekonstrukcji temporalnej DLSS.

## 51. Zintegrowana poza GPU ciała i głowy — 0.19.0

Wdrożono łącznie zakres zaakceptowany po 0.18: rzeczywiste źródło skinningu,
odczyt użytej palety na GPU, dynamiczne kości rigów ciała/głowy i jedną nakładkę
po DLSS. Szczegółowy kontrakt, adresy, limity i statusy opisuje sekcja
„Paleta GPU, ciało i głowa — 0.19.0 / cvdc.14” w redgraph-integration.md.
Źródło wyznacza dispatch komponentu do runtime bindingu i zgodność z przypiętym
zasobem, a nie nazwa komponentu. Obsługiwany morph używa faktycznego baseMesh
oraz tablicy override. Kontrole pochodzenia i stabilności pozostają aktywne.

GPU czyta bieżący raw VS t10 przez prawdziwy descriptor, offset i stride z
INSTANCE_SKINNING_DATA w faktycznej instancji IA. Kopia przy danym drawie jest
uporządkowana w grafie klatki, ma marker i zakończony fence. Porównujemy pełne
bajty palety i transformację instancji. Kontrakt jest ograniczony do 67
zaudytowanych VS, layout64 i pojedynczego wystąpienia w zakresie. Nieobsługiwane
warianty mają jawny brak potwierdzenia; nie stają się true po kompilacji.
Nie jest to potwierdzenie compute skinningu BLAS ani pełnej rekonstrukcji DLSS.

JSON21: skinning_observation.samples zawiera source_component_id, rig_id,
source_rig_matches_pin, source_variant, model_transform_qs i gpu_palette.
checks[] to odrębne hierarchie źródłowe tego samego NPC z pełną domeną kości,
pozycją world lub null/status dla braków. Nie sklejamy rigów i nie wymyślamy
brakujących kości. Cyjan=GPU potwierdzone, niebieski=CPU, pomarańczowy=graf.

Wydanie: kolektor0.19.0, REDGraph0.6.0+cvdc.14, skinning API3, pozostałe ABI/API
bez zmian. Jedna paczka końcowa. Nie wykonano próby runtime. Akceptacja w grze
wymaga kolejnych F8, twarzy z bliska, postaci w ruchu i LOD w oddali: brak crasha,
spójne ID/rig i wyniki GPU oraz zgodna wspólna nakładka po DLSS.

Zgodność palety nie zastępuje zgodności pozy: zapisane model-space QS muszą
numerycznie odtworzyć CPU palette przez wybraną inverse-bind, zgodnie z
konwencją natywnego kernela. status5 i pose_palette_consistent=false zachowują
dane, ale blokują szkielet z tej próbki oraz potwierdzenie źródłowej pozy.
Tolerancja to obwiednia błędu arytmetyki float; GPU nadal wymaga zgodnych bitów.

## 52. Korekta wersji palety i eksportu — 0.20.0

Zakres zaakceptowany: wyjaśnienie i naprawa różnic CPU/GPU, poprawny JSON pozy,
jedna paczka do wspólnego sprawdzenia bez usuwania kontroli zgodności.
Szczegóły implementacji i wyniki dziewięciu przechwyceń 0.19.0 zapisano
w sekcji „Dopasowanie wersji CPU/GPU i eksport — 0.20.0 / cvdc.15” dokumentacji
integracji. Całość mieści się w istniejących plikach hosta i kolektora.

Append zamraża historię ukończonych wersji. Po fence dopuszczamy tylko dokładne
pełne dopasowanie do rzeczywistej palety GPU i prawdziwego źródła skinningu;
równocześnie wymagamy poprawnego odtwarzania palety z QS i inverse-bind.
Nie dołączamy późniejszych aktualizacji ani nie wybieramy wersji po czasie.
Niejednoznaczność pozy/mapowania przy tej samej palecie pozostaje jawna.
Writer otrzymuje całą wybraną wersję, a JSON22 zachowuje pierwotne różnice
oraz sekwencje przed i po dopasowaniu. Kości checks[] i nakładka korzystają
z tych samych pozycji/dostępności, także dla głowy i częściowych szkieletów.

Wydanie: kolektor 0.20.0, host cvdc.15, skinning API 4, JSON22; pozostałe
ABI/API i zależności bez zmian. Ostateczna ocena zgodności w ruchu po DLSS
wymaga nowej próby użytkownika; stare dane nie zawierają historii potrzebnej
do odtworzenia wyniku dopasowania.

## 53. Ponawianie dowodu GPU i jednorodna poza — 0.21.0

Zaakceptowano ponawianie admission przy następnych drawach, szczegółowe przyczyny
odrzucenia oraz składanie ciała/głowy z potwierdzonych próbek GPU. Nie usuwamy
kontroli ani nie dopuszczamy nowych shaderów bez audytu. Implementację i kryteria
próby opisuje „Kolejne drawy i szkielet GPU — 0.21.0 / cvdc.16” w integracji.

Każda próba zachowuje własny draw/reason/hash. Wybór późniejszego drawu daje
dowód wyłącznie dla niego, nie dla wcześniej odrzuconego. Nagrana kopia nadal
wymaga pełnego dokładnego dopasowania i kontroli QS. CPU i graf pozostają
surową bazą porównawczą w JSON, bez domieszki do nakładki. Prawdziwy konflikt
między potwierdzonymi kośćmi oznacza null ze statusem, bez uśredniania.

Wydanie: 0.21.0 / cvdc.16 / skinning API 5 / JSON23. Nowa próba w grze musi
potwierdzić odzyskiwanie dowodu przy kolejnych drawach i zgodność ciała/głowy
po DLSS, zwłaszcza w ruchu. Dotychczasowe dane nie dowodzą, że każdy z 18
wariantów ma obsługiwany VS/layout; to pozostaje jawne w metadanych.

## 54. Zbiorczy katalog wariantów skinningu — 0.22.0

Użytkownik zaakceptował zbiorczy audyt obu cache shaderów gry i rozszerzenie
obsługi zweryfikowanych wariantów z zachowaniem kontroli zgodności.
Audyt obejmuje 4388 unikalnych kontenerów VS; 2369 ma potwierdzony odczyt bieżącej
palety float3x4 z raw t10 i użycie jej w SV_Position. Pełna metoda, odrzucenia,
rodziny oraz sumy cache/katalogu znajdują się w „Zbiorczy audyt cache VS —
0.22.0 / cvdc.17” dokumentacji integracji i UPSTREAM.json.

W istniejącym instance_mask.cpp rozszerzono posortowany katalog 67 → 2369 VS,
w tym trzy blokujące odczyty w 0.21.0. Nie zmieniono whitelist masek/PS,
shaderów kopiujących, layoutu, kontroli zasobów/grafu, tolerancji CPU/GPU ani
wyboru potwierdzonych kości. Aktualizacja cache nie jest automatycznie zaufana.

Paczka: 0.22.0 / cvdc.17; API i schemat JSON bez zmian. Kompilacja i statyczny
audyt wymagają uzupełnienia próbą w grze. Rozpoznanie różnych transformacji
ciała i akcesoriów pozostaje oddzielnym zakresem; nie zwiększono tolerancji.


## 55. Osobny world szkieletu i siatek — 0.23.0

Kolektor 0.23.0 / host cvdc.18 / skinning API 6 / JSON24. Istniejący dowód
palety pozostaje niezależny od dowodu source world. Rzeczywisty parent binding,
child-local, natywny Compose i payload publikacji muszą zgadzać się z odczytem
settera render proxy, następnie z zamrożonym append i IA GPU tej klatki.
Nie ustalamy source world z nazwy ciała, world encji, QPC ani dopasowania macierzy.
Szczegółowy zakres hooków/statusów i ograniczenia: sekcja „World szkieletu
oddzielony od siatek — 0.23.0 / cvdc.18” w redgraph-integration.md.

Szkielet i checks używają source world; siatka zachowuje własny world GPU.
Wspólne kości nadal wymagają zgodnych pełnych QS oraz istniejącej tolerancji
world 1 mm, bez uśredniania. Przy braku source world punkty są null i nie trafiają
na nakładkę. Zachowujemy poprawne obrazy, maski, palety i surowe world siatek.
Bezpośredni binding do przypiętego źródła, unit scale i publikacja 32d400 to
obsługiwany zakres. Pozostałe warianty mają jawny status. Limit CPU 64 MiB
obejmuje nowy rejestr; przepełnienie odrzuca capture. Jedna paczka obu DLL.
Próba runtime ma objąć NPC w czapkach, głowy oraz ruch; nie jest zastąpiona
kompilacją ani samą wizualną zbieżnością nakładki.


### Korekta 0.23.1: granica hooka publikacji

Crash startowy 0.23.0 wynikał z zachowania R10 przez natywny konstruktor
32d400 ponad standard ABI. W cvdc.19 detour przeniesiono na sender 32d3bc,
a konstruktor i wspólny Compose pozostają bez hooków. Matematyka Compose na
własnych kopiach musi odtworzyć rzeczywiste world dziecka i payload sendera.
Odbiór, append, GPU, tożsamości oraz dotychczasowe tolerancje nadal obowiązują.
Szczegóły dowodu awarii i zakres w redgraph-integration.md (0.23.1 / cvdc.19).


### Korekta 0.23.2: receiver kolejki i statusy world

Host cvdc.20, skinning API7, JSON25. Odbiór normalnej aktualizacji obserwujemy
w Mesh vtable+88 (29aa60), wywoływanym przez 32dbc6. Dotychczasowy +90/2e78c20
nie obsługiwał tej kolejki. Zachowujemy trzy argumenty i bool oryginalnej metody.
Warunki tożsamości, payload, source/local, append i GPU nadal obowiązują.
Niepotwierdzone wieloinstancyjne world pozostają niedostępne z jawnym powodem.
Brak odbioru nie jest konfliktem tożsamości. observation_status zachowuje przyczynę
z odbioru, status końcowy ujawnia ewentualną późniejszą niezgodność. Brakujące ID
oraz zdarzenia mają null; world i overlay nadal wymagają pełnego dowodu.
Zakres plików, RVA i kryteria próby opisuje sekcja 0.23.2 w redgraph-integration.md.


### Korekta 0.23.3: oba sendery world

Host cvdc.21, API7/JSON25 bez zmian. Sendery 32d3bc i 3dbbdc korzystają ze wspólnej
rejestracji i kontroli źródła/payloadu. Drugi przekazuje dodatkowe referencje
skinningu, zachowując sześć argumentów oryginału i jego zarządzanie zasobami.
Normalny receiver +88, frozen append, exact GPU i dotychczasowe tolerancje nadal
obowiązują. Brak rozpoznania bindingu nie jest omijany. Syntetyczny world wielu
instancji pozostaje osobną, niepotwierdzoną ścieżką. Szczegóły 0.23.3 w dokumentacji
integracji; jedna wspólna paczka do próby ruchu, ciała/głowy oraz czapek.


### Korekta 0.23.4: dowód przyjęcia i generacja world

Host cvdc.22, API7/JSON25 bez zmian. Próba sendera nie jest publikowanym dowodem.
Wymagamy nowego, jednoznacznego slotu wspólnej kolejki z pełną zgodnością danych.
Receiver zamraża rekord tego slotu i generację world przed oryginałem; reset
unieważnia stare callbacki, także przy ponownej rejestracji źródeł. Ponowne użycie
slotu, nakładanie operacji i pominięcie przez kolejkę nie tworzą potwierdzenia.
Tolerancje i kontrole GPU/source pozostają zachowane. Szczegóły protokołu,
pamięci i ponownego review w sekcji 0.23.4 dokumentacji integracji. Jedna paczka
po kompilacji i kontroli ZIP; poprawność runtime wymaga próby F8.


### Aktualizacja 0.24.0: runtime attachment i obie drogi world

Host cvdc.23 / skinning API8 / JSON26. Obserwujemy 93a638 i 329890. Źródło
pochodzi z runtime ITransformAttachment, nie definicji parentTransform ani TLS
propagatora. Audytowany caller potwierdza attachment/source/child/bufor wyniku
przez pasywny Windows unwind. Dalej obowiązują kontrole Compose, unit scale,
źródła/rigu, publikacji, konkretnego wpisu kolejki, odbioru, append i GPU.
Update bez resolvera, slot i nieznane warianty mają jawny status, bez fallbacku.
JSON zapisuje update_path, binding_kind oraz dokładne przyczyny odrzucenia.
Szczegóły callsites i zakres: redgraph-integration.md, sekcja 0.24.0.
Jedna wspólna paczka; walidacja w grze nadal wymagana.


### Aktualizacja 0.24.1: flagi i certyfikat world konkretnego drawu

Host cvdc.24 / skinning API9 / JSON27. Flagi runtime attachmentu nie stanowią
uniwersalnego testu aktywności; dopuszczenie wymaga potwierdzonego wywołania
resolvera i istniejących kontroli źródła/rigu/Compose/publikacji/odbioru/GPU.
Zachowujemy surowe flagi i kontrolę ich stabilności. Certyfikat world zostaje
zamrożony z append drawu nagrywającego kopię GPU; poprzednie powody odrzucenia
pozostają w rejestrze prób. Historię CPU, tolerancje i world siatki zachowujemy.
Konflikty potwierdzonych źródeł/source-local są trwałe, a brak innego dowodu nie
jest konfliktem ani pretekstem do podmiany certyfikatu nagranej kopii.
JSON27 rozdziela sample_collection_incomplete, exported_samples_world_verification
oraz skeleton_output_status, bez deklarowania pełnego szkieletu przez samą
kompletność próbek. Szczegóły i zakres: redgraph-integration.md, sekcja 0.24.1.


### Podział odpowiedzialności: przechwycenie i kwalifikacja datasetu

Niniejsze ustalenie zastępuje wcześniejszy wymóg odrzucania przez mod całej
klatki z pominiętą postacią lub ciałem przed zapisem.

Mod odpowiada za techniczną poprawność przechwycenia: zapis wymaganych obrazów,
bezpieczny odczyt GPU, istniejące kontrole klatki i widoku, budżety pamięci oraz
atomową publikację plików. Krytyczny błąd odczytu, przepełnienie, potwierdzona
niespójność wymaganych danych przechwycenia albo błąd dysku odrzuca całą próbę.
Nie osłabiamy dotychczasowych kontroli synchronizacji, źródeł danych ani tolerancji.

Zapis moda stanowi materiał źródłowy do oceny offline. Technicznie poprawne
obrazy mogą zostać zapisane z częściowymi lub nieweryfikowanymi anotacjami,
których braki i przyczyny są jawne w metadanych. Dotyczy to m.in. niedostępnej
pozy, niepotwierdzonego world, konfliktu kości czy częściowego pokrycia maski.
Mod nie zastępuje braków zgadywaniem i nie oznacza niepotwierdzonych danych jako
poprawnych. Sam zapis przechwycenia nie jest akceptacją próbki do datasetu.
Późniejsze wymaganie dla wybranego eksportu pozy 2D lub 3D opisuje sekcja
[pełnego szkieletu animowanego](#pełny-szkielet-animowany-03616).

Aplikacja Python kwalifikuje materiał do eksportu datasetu według uzgodnionych
kryteriów. Ocenia kompletność plików i anotacji, zgodność klatki/identyfikatorów,
dostępne dowody GPU/world, konflikty kości i wymagane pokrycie. Odrzucona klatka
jest wykluczana z eksportu z konkretną przyczyną. Oryginały pozostają do diagnostyki
i ponownej kwalifikacji po zmianie kryteriów; ich usuwanie wymaga osobnego
uzgodnienia. Ponowna ocena nie wymaga przebudowy moda ani nowej sesji gry.

Widoczna postać/ciało bez wymaganych poprawnych oznaczeń wyklucza klatkę z
docelowego datasetu, również gdy jest to przygotowane ciało lub dekoracja poza
obsługiwaną reprezentacją NPC. Mod może zapisać ją jako materiał źródłowy.
Nie dodajemy teraz do moda detekcji tych przypadków ani ich maskowania/rigów.
#### Planowana kontrola kompletności masek z RGB

W pracach nad aplikacją offline wprowadzimy niezależną segmentację z RGB.
Porównanie z maską moda w tej samej klatce i domenie rozdzielczości ma
wskazywać widoczne postacie bez etykiety, istotne ubytki sylwetki oraz
niejednoznaczne przypisania w tłumie. Wyraźne braki wykluczają próbkę
z eksportu z podaniem przyczyny. Przypadki niejednoznaczne trafiają do
ręcznej oceny. Oryginalne obrazy, maski i identyfikatory zachowujemy.

Segmentacja wskazuje rozbieżność pokrycia. Ustalenie, czy jej przyczyną
był shader, wymaga danych diagnostycznych drawów. Wybór modelu i progów
automatycznego odrzucania ustalimy podczas prac offline po ocenie ręcznie
sprawdzonych klatek. Pokrycie filtra będzie przedmiotem walidacji.

Na tym etapie zmieniamy wyłącznie specyfikację odpowiedzialności. Aplikacja
Python, mechanizmy kwalifikacji i format jej raportu nie są jeszcze implementowane.

### Aktualizacja 0.24.2: zakres sample_collection_incomplete

Kolektor 0.24.2 / JSON28, host cvdc.24 i skinning API9 bez zmian.
Próbki pobieramy tylko dla ID przekazanych do WatchNpcSkinning po próbie
widoczności. Kandydat frustum spoza tego zbioru jest świadomie nieobserwowany,
więc brak jego próbki nie ustawia sample_collection_incomplete. Błędy rejestracji,
braki, konflikty i błędy odczytu wewnątrz obserwowanego zbioru nadal są raportowane.

Obserwowany zbiór zachowujemy przez ponowne uzbrojenie końcowej klatki,
niezależnie od ponownej selekcji frustum i końcowej maski. Stop/anulowanie go
zeruje; wynik klatki posiada własną kopię posortowanych ID, wynik rejestracji
oraz licznik pominiętych zakresów draw spoza zbioru. Nowo widocznym osobom nadal
zapisujemy brak próbki pozy, bez usuwania ich z maski. Nie zmieniamy kontroli
GPU/source world, progów tolerancji, masek, rigów ani synchronizacji po DLSS.


## Kamera GPU i odniesienie po DLSS — 0.25.0

Zapisujemy CPU cb12 oraz odczyt rzeczywiście związanego VS b1 przy jednym
kwalifikowanym draw głównego GBuffer. Katalog 1501 audytowanych VS i jego hash
są w manifeście. Audyt obejmuje SV_Position z rows 28..31 oraz odejmowanie
integer origin row 38 / 131072. To dowód reprezentatywnego draw, nie wszystkich
materiałów. Certyfikat zawiera frame/view/draw, VS hash, viewport, źródłowy
write/buffer-ref i 40 wierszy b1 jako uint32, bez adresów.

Kopia wymaga zatwierdzonego grafu, znanych tabel CBV/heaps, markera frame/draw
oraz fence. Porównujemy pełną projekcję GPU z niezmienionym cb12 z draw i obu
callbacków obrazów, także reversed depth W-Z. Nie dopasowujemy macierzy.

Dla DLSS pasywnie obserwujemy slSetConstants/slSetTag/slEvaluateFeature.
Wymagamy poprawnych GUID/wersji, callsite gry 2.5, kontekstu node/view, tej samej
klatki/tokenu/viewportu/listy, udanego SR lub RR oraz zgodności rzeczywistych
zasobów i extentów obrazów. Tagi zamrażamy przed Evaluate, kontrolujemy wersję
stałych. resource_match_mask: bit 1=RGB wejściowe, 2=depth, 4=RGB wyjściowe.
Nie dopasowujemy po samym rozmiarze. Frame Generation nie zastępuje tego dowodu.

Native zachowuje jittered projekcję rasteryzacji. RGB po DLSS otrzymuje
zaobserwowaną projekcję bez jittera dopiero po potwierdzeniu kamery GPU,
pozy/osi Streamline, macierzy odwrotnej, głębi, jittera i zasobów. Rzeczywiste
składniki off-center pozostają. Bez szukania znaku/offsetu o najmniejszym błędzie.
Tolerancje skinningu/world pozostają bez zmian.

JSON29 dodaje verification_status, gpu_camera, dlss_input, projection_domain,
output_view_to_clip, viewport i rozdzielczość. Niedostępna projekcja wyjściowa
jest null. Brak dowodu kamery jest jawnym brakiem anotacji i nie usuwa poprawnych
obrazów źródłowych. Błąd markera/readback nagranej kopii odrzuca capture.
Kwalifikacja źródła do datasetu pozostaje odpowiedzialnością Pythona.

pose_check.dds korzysta z potwierdzonej projekcji po DLSS; camera_check.dds
porównuje punkty statycznej sceny między przechwyceniami na RGB po DLSS.
Obrazy źródłowe, resolve i włosy pozostają bez zmian. Post depth jest point-map
native depth, a maska także nie jest temporalną rekonstrukcją. Nie deklarujemy
zgodności każdego zrekonstruowanego piksela RGB z bieżącą geometrią.

Próba odbiorcza jednej paczki: kilka F8 ze statyczną kamerą, ruchem kamery oraz
poruszającymi się NPC, z włączonym DLSS/FG i motion blur. Oceniamy statusy,
błędy i nakładki głównie po DLSS. Brak audytowanego VS, nieznany crop/upscaler
lub brak obserwacji API oznaczamy jawnie. Kompilacja ani round-trip macierzy
nie zamykają walidacji runtime.


## Historyczne podejście 0.25.1 — zastąpione po review przez 0.25.2

Próby 0.25.0 z 16 listopada 00:04:51, 00:04:55 i 00:05:07 potwierdziły
kamerę VS b1 w trzech klatkach (98445, 98774, 99691). Przeszły GPU marker/fence,
view/viewport oraz zgodność pełnej projekcji z cb12. Publiczne DLSS SR użyło
tego samego tokenu, viewportu i listy; wejściowe i wyjściowe RGB pasowały.
resource_match_mask=5 wynikało z fizycznie innego zasobu depth. Nie był to dowód
błędnej kamery. Kontrola równości wskaźnika zablokowała dalszą walidację.

Prześledzono lokalny EXE 2.5: ApplyDLSS przy 77f2e3 wywołuje manager 228f210.
Depth pochodzi z flow 0xdebf0c27; tag głębi przy 228f47b trafia przez wrapper
2e8175c i SetTag przy 2e818d9. Evaluate jest przy 228f815. To ModifiedDepth,
nie zapisywane geometry depth 0x61f178d4. Bieżący shader
m_postFXWeaponDepthCorrection e8544afe49d22533c310e38b5da3c9cc zachowuje odczyt
poniżej float32(0.9), a dla wyższych wartości rekonstruuje/koryguje głębię broni.
Z tego kodu pochodzi granica zakresu; nie dodajemy tolerancji geometrycznej.

Poprawka zachowuje dotychczasowe obrazy. Dodaje prywatny odczyt GPU rzeczywistej
głębi przed Evaluate. Kopia wymaga tej samej listy z TLS, opróżnienia istniejącej
kolejki barier przez mechanizm REDGraph i znanego stanu płaszczyzny 0. Po kopii
odtwarzamy dokładny stan. Własny marker i fence potwierdzają wykonanie. Bufory
oraz zasób zwalniamy przez retire, z wyrównaniem alokacji w budżecie. Brak
prawidłowego zakończenia nagranej kopii odrzuca capture.

Snapshot jest porównywany ze wszystkimi pikselami zapisanego geometry depth
jako float32 bit po bicie. Niepoprawne wartości lub różnice poza zakresem
korekcji blokują potwierdzenie. Różnice w zakresie >=0.9f są dopuszczone tylko
przy obserwacji audytowanego PS w ModifyDepth w tej samej klatce/grafie/widoku.
Nie zmieniamy starego direct resource_match_mask: pozostaje 5. Nowy dowód jest
w camera.dlss_depth_correspondence: frame, źródło, status/reason, liczby porównań,
różnic, różnic poza zakresem korekcji, niepoprawnych pikseli i obserwacja shadera.
Dowód GPU powiązania nie jest twierdzeniem o identyczności obu tekstur przy
różnicach ani niezależnym odtworzeniem skorygowanych pikseli broni. Python może
wykluczyć je przy kwalifikacji. Nie zapisujemy dodatkowego obrazu do datasetu.

Przeszła jednorazowa kontrola dalszej logiki kamery na rzeczywistych zapisanych
macierzach z trzech prób, przy dostarczonym modelowym wyniku dowodu głębi.
Reszty kontroli nie pomijano: przeszły pozycja, osie, odwrotna projekcja i jitter
(błędy macierzy jittera maks. 3.1e-11). Celowo błędny depth jest odrzucany,
a wcześniejsza flaga verified zerowana. To nie jest próba nowej kopii GPU w grze.
Nakładka po DLSS użyje projekcji bez jittera po przejściu całego łańcucha.

Do odbioru pozostaje jedna paczka i F8 w grze: dwa ujęcia w podobnym kierunku
ze wspólną sceną, następnie NPC/kamera w ruchu. Sprawdzamy Camera proof,
DLSS depth link, JSON30 i pose_check. Temporalnej dokładności każdego piksela
DLSS oraz pełnej kwalifikacji datasetu nadal nie deklarujemy.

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


## 0.27.0 — odroczone stany i bezpieczny snapshot depth

Zakres zaakceptowany przez użytkownika, w tym własny shader odczytu głębi.
Zmiany pozostają w istniejących plikach audytu: engine_250.hpp, render_flow.cpp,
internal.hpp, instance_mask.cpp/.hpp, rg_host.h, CMakeLists.txt oraz kodzie
kolektora frame_readback.cpp/capture.cpp. Nie dodajemy osobnego frameworka.

1. Jawna historia bariery tej samej listy/generacji pozostaje podstawowym
   źródłem stanu. Przy potwierdzonym pierwszym użyciu można odczytać lokalny
   rejestr silnika i mapę odroczonych wymagań. Sentinel nie oznacza COMMON.
   Utrata historii, split, aliasing i dotychczasowe przepełnienia blokują fallback.
2. Dowód oczekuje na obserwację natywnego resolvera 337F20, także wewnątrz
   scalania 3E6CFC. Sprawdza źródło TextureRef/COM, kontekst i generację przed
   i po oryginale. Każdy odcinek wymaga obserwowanej bariery albo potwierdzonego
   braku potrzeby zmiany stanu. Kotwica to rzeczywisty globalny wpis silnika
   albo dokładny stan z jawnej historii prefixu; nie wybieramy według czasu CPU.
3. ExecuteCommandLists potwierdza prefix przed body na rzeczywistej kolejce
   direct. Duplikat, odwrotna kolejność, nakładające się wywołania i zmiana
   generacji nie tworzą certyfikatu. Anulowanie/rearm unieważnia stare dowody.
4. Geometry depth i wejście DLSS kopiujemy shaderem pixel `Texture2D<float>.Load`
   + `asuint` do prywatnego R32_UINT. Nie wykonujemy barier na oryginalnych
   teksturach odczytu. Shader wymaga zaobserwowanego PSR w dozwolonej kombinacji
   flag odczytu. Źródła R32_FLOAT, R32_TYPELESS i R32G8X24_TYPELESS, pojedyncza
   warstwa/mip/sample; pozostałe warianty mają jawny brak obsługi. Prywatny obraz
   przechodzi RT/COPY_SOURCE/RT; wynik zapisujemy jako dotychczasowy R32_FLOAT.
   Oryginalny target ModifyDepth kopiujemy tylko przy dokładnym DEPTH_WRITE.
5. Własny przebieg zachowuje stan graphics i compute: PSO, root, heaps, obie
   domeny tabel, OM, viewport, scissor i topology. Nie uruchamiamy go przy
   nieznanych queries/predykacji lub niemożności odtworzenia stanu. Natywny
   graphics root zweryfikowany w obu creatorach 2.5 zawiera wyłącznie tables.
6. API5 dopisuje trzy rg_depth_state_proof na końcu rg_camera_depth, bez zmiany
   starego prefiksu. JSON33 zapisuje pochodzenie, lokalny/first/resolved state,
   generację, liczbę odcinków, anchor_source, status i nazwany reason. Role:
   producer_input / producer_target / dlss_input. Status 0=brak, 1=oczekujący,
   2=potwierdzony, 3=odrzucony. state_source 1=jawna bariera, 2=rejestr natywny;
   anchor_source 1=jawna historia, 2=globalny wpis rozliczenia. Dla jawnej historii
   submission_verified oznacza istniejącą podstawę lokalną, bez nowego proof_id.
7. Claim i każdy odcinek zużywają wpis z dotychczasowego globalnego limitu
   131072; prywatny rejestr ma 8 slotów i maks. 256 odcinków na dowód.
   Nie skracamy dowodu: przepełnienie odrzuca całe przechwycenie. Własne obrazy,
   sterty i readback wliczamy do 512 MiB; zwalnianie przez retire, także przy
   anulowaniu. Krytyczne błędy nagranych kopii/markerów nadal odrzucają capture.

reason audytu 172=limit dowodów natywnych, 173=niepotwierdzony stan natywny,
174=nieodtwarzalny stan własnego odczytu. Szczegółowe reason dowodów zawierają
nazwy w JSON/logu. correction_verified wymaga wszystkich trzech dowodów,
pełnych porównań input/replay/tag i dotychczasowych kontroli kamery/Evaluate.
Nawet bitowo równe depth nie obchodzi potwierdzenia stanu wejścia DLSS.

Odbiór F8: bez broni oraz z bronią, także kamera/NPC w ruchu. Wymagamy realnych
liczników pełnego obrazu, zerowych różnic input/replay/tag, poprawnych markerów,
state_proofs_verified oraz niezależnego camera_and_jitter_verified. Sama
kompilacja, modelowy test lub wygląd obrazu nie zamyka walidacji w grze.


## 0.28.0 — pełna ścieżka stanu po aliasingu

Zakres obejmuje poprawki uzgodnione po trzech nieudanych audytach0.27.0 oraz
luki przywracania stanu i budżetu znalezione w całościowym review. Pliki i
technologie pozostają zgodne z0.27.0, bez nowych bibliotek/klas/frameworka.

- Obserwujemy całe native alias sendery3E3540(tekstury),3E8C04(bufory) i
  faktyczne reseed3E380C dla tekstury, z zachowaniem TLS/epoch i ABI. Rejestr
  zapisuje dokładny indeks/payload w kolejce native przed flush. COMResourceBarrier
  potwierdza zgodne list/gen/ptr/count/caller3E3BDB i jednorazowo zużywa świadectwo.
- Tylko tak zakwalifikowany native alias ogranicza utratę stanu do Before/After.
  Inny alias z nieznanym zakresem zachowuje globalne unieważnienie. Nie deklarujemy
  znajomości fizycznych offsetów heap ani niezależnego audytu ich nakładania.
- Reseed depth jest zbierany tylko dla dwóch nazwanych zasobów w wybranej
  klatce/main view. Każdy seed ma własne ID, COM, list/gen, rzeczywisty wynik
  local state oraz świadectwo bariery. Brak first-use po takim reseed jest legalny;
  nie oznacza to dopuszczenia samego nieudokumentowanego stanu lokalnego.
- Podział płaszczyzn dopuszcza native proof dla depth mimo wpisu wyłącznie
  stencil. Nie omija split depth, utraty historii ani limitów. Bufory starych
  bucketów nie są czytane przy count=0, tak jak w natywnym lookup1DC4F4.
- In-place global resolution używa osobnej kotwicy bez self-edge. W audytowanym
  callerze merged root current map jest najpierw czyszczona; inny wariant ma
  dokładny powód odmowy. Wynik resolved_state jest jawny dla kotwicy. In-place wymaga wcześniejszego
  transferu i relacji prefix przed body; nie dopuszczamy bariery dopisanej
  po snapshotcie do tej samej listy. Końcowy stan prefixu musi nadal pokrywać
  wymaganie body.
- Pierwotny odczyt shaderem, replay VS/PS, pełne porównania, wszystkie markery,
  fence, lifecycles0/1/2, jedyny Evaluate, token/viewport i camera pozostają.
- Poprawiono przywracanie natywnego compute root/tables po wszystkich inline
  dispatchach i merge, unieważnianie wiedzy po ExecuteBundle oraz exact accounting
  bazowych alokacji GPU. Limit512MiB i pozostałe limity bez zwiększania.

API6 dopisuje na końcu rg_camera_depth producer_binding_reason,
dlss_binding_reason, producer_setup_step, dlss_setup_step. Prefiksy API4/5
pozostają ograniczone struct_size. JSON34 zawiera te pola oraz nazwane przyczyny.
state_source3 / anchor_source3 oznacza native reseed powiązany z aliasem;
status pending nie staje się verified przed rzeczywistym submission tej listy.
Nie jest to self-edge ani zgadywany stan z wrappera Streamline.

Binding reasons:1=brak tożsamości list4,2=PSO,3=graphics root,4=historia compute
root,5=OM,6=heaps,7=topology,8=viewport,9=scissor,10=nieznana predykacja,
11=aktywna predykacja,12=historia queries,13=aktywne query,14=nienatywny GSroot,
15=niezweryfikowany layout compute. Zero oznacza brak odmowy tej bramki;
nie dowodzi wykonania późniejszych etapów.

Producer setup step:0=walidacja,1=prywatny odczyt,2=replay resource,3=DSV,
4/5/6=input/output/replay readback,7=constants pipeline,8=constants GPU,
9=constants readback,10=marker upload,11=map marker,12=map constants,
13=nagrane komendy. DLSS steps:0=walidacja,1=prywatny odczyt,2=footprint,
3=budżet,4=readback,5=marker upload,6=map marker,7=map readback,8=nagrane komendy.
Pełne nazwy reason stanów są w JSON/logu; status0 ma not_attempted.

Odbiór wymaga nowych ujęć w grze i pełnych wyników trzech porównań oraz osobnego
certyfikatu kamery. Nie uznajemy tej wersji za potwierdzoną przez sam build/review.

## 0.29.0 — wspólny compute odczytu głębi

Oba techniczne snapshoty (geometry input oraz tagged DLSS input) używają
jednego CS: Texture2D<float>.Load, asuint, RWTexture2D<uint>. Dispatch 8x8
sprawdza granice, bez interpolacji i zmiany stanu źródła. Wymagany znany
NPSR oraz dotychczasowy certyfikat stanu/submission. Wyjściowy UAV R32_UINT
przechodzi wyłącznie UAV -> COPY_SOURCE -> UAV. Pełna domena pikseli pozostaje.
Preflight zbiera wszystkie właściwe braki wiązań i opisu źródła przed komendami.
Nie wymaga IA/RS/OM dla compute. Odtwarzane PSO/CS root/heaps/GS i CS tables
muszą mieć znane pochodzenie; nieznany root nie jest domyślnym pustym rootem.
Original ModifyDepth VS/PS replay zachowuje własne kontrole grafiki/topologii.

API7 dopisuje read_conditions[2] i producer_tag_comparison_performed za
prefiksem API6. JSON35 zawiera evaluated/failed, opis źródła i nazwane braki.
Brak tag snapshotu ma oddzielną przyczynę175 i null liczby różnic; rzeczywiste
porównanie nierównych pikseli nadal ma powód134. Budżety, tolerancje, markery,
GPU fence, pełne porównania i atomowy zapis nie są osłabione. Odbiór wymaga F8.

## 0.30.0 — stosowalność odczytu palety i przyczyny braków

Legacy snapshot niezmieniony. Osobne zapytanie skinning_draw_status dopisane do
host API identyfikuje rzeczywisty draw, frame, list generation, watch epoch,
owner generation, hash siatki/VS i kwalifikację IA. Klasyfikator wymaga właściwej
instancji węzła zatwierdzonego grafu, głównego widoku oraz oryginalnego PSO.
Dwa audytowane MeshStatic VS mogą uzasadniać oczekiwany brak bezpośredniego
odczytu palety; to nie dowód braku wcześniejszej deformacji compute ani pozy.
Klasyfikacja jest oddzielna od whitelist maski i zamrażana przed prywatną pracą GPU.

Kolektor odpytuje stosowalność wyłącznie po RG_E_UNAVAILABLE. FULL/ARG i inne
błędy nie mogą stać się oczekiwanym brakiem. Przy istniejącym rekordzie wszystkie
dotychczasowe kontrole są wykonywane. Wcześniejsze odrzucenie może nadal ustawiać
sample_collection_incomplete, nawet jeśli późniejszy resolve GPU się powiedzie.
collection_events zachowuje te zdarzenia i pierwotne statusy. Kontrole GPU/world,
maski, obrazy i tolerancje pozostają bez zmian. CPU64MiB obejmuje rezerwowaną
pojemność dziennika; przekroczenie odrzuca próbę zamiast ucinać dane.

Host cvdc.34/skinning API10, JSON36, camera API7. Odbiór wymaga nowych F8.
Ta zmiana nie naprawia odrębnej awarii natywnej puli uchwytów buforów.

## 0.31.0 — zachowanie wejścia producenta i zapisów do głębi

Zakres zaakceptowany: eksport wejścia ModifyDepth, bitowej mapy różnic i dziennika
komend do tego samego zasobu w przechwytywanej klatce, bez zmiany kwalifikacji.
Nowe obrazy są w `pre_dlss/modify_depth_input.dds` (R32_FLOAT) oraz
`pre_dlss/modify_depth_difference.dds` (R32_UINT, 0 identyczne / 1 różne bity).
Pełny licznik mapy musi zgadzać się z producer_input_differences audytu.
Rzeczywisty format źródła i footprint/pitch compute copy są zachowane w JSON.

`modify_depth_audit` zawiera 1004 słowa uint32 stałych GPU w kolejności
b0[132], b1[216], b6[28], b12[628], bez nagłówka markera. Dziennik posiada
frame, signature grafu, identyfikatory generacji list, hash/nazwę węzłów,
rodzaj komendy, depth-write/depth-func PSO jeśli znane, viewport/scissor,
podzasób i target_matches. Nie zawiera wskaźników silnika. Nieznane dane
pozostają null lub jawnie unknown; nie są przydzielane do producenta przez nazwę.

Obserwacja obejmuje draw/indexed/indirect, clear depth, copy texture/resource/tiles,
resolve/resolve-region, discard, alias oraz granice render pass/bundle. Render
pass i bundle nie są rozwijane w pełny dowód zapisów; coverage_unknown pozostaje
jawne. Zasób bez ALLOW_UNORDERED_ACCESS nie jest samodzielnym dowodem braku
zapisów przez alias. Powiązanie celu opiera się na tożsamości przypiętego COM.

Relacja between_snapshots: 0 nieznana, 1 poza przedziałem, 2 wewnątrz. Wymaga
submission typu1 lub porządku tej samej generacji listy wewnątrz grupy. Sam
record_id jest kolejnością rejestracji CPU. Dziennik wskazuje potencjalnych
producentów; przyczynę zmian konkretnych pikseli trzeba potwierdzić danymi.
Nie podnosi correction_verified i nie omija błędu132. Krytyczny błąd eksportu,
marker/readback lub overflow odrzuca całą próbę. Oba dodatkowe DDS i JSON są
częścią sprawdzenia miejsca, atomowego zapisu oraz kontrolowanego sprzątania.

Odbiór: nowe F8 na tej samej scenie bez broni i z karabinem/lunetą. Zestawić
obszar mapy różnic z RGB, wejściem producenta i późniejszą geometrią oraz
potwierdzonymi relacjami dziennika. Nie deklarować zakończenia audytu depth
przed próbą w grze. Natywna awaria puli BufferRef pozostaje osobnym zagadnieniem.

## 0.32.0 — jednolite rozdzielenie wersji depth i kontrola pozycji

Każdy punkt odczytu zachowuje własną domenę. Wcześniejszy ModifyDepth input
jest niezależnym obrazem diagnostycznym; nie tworzymy dla niego nieistniejącej
wcześniejszej pary RGB. Późniejsza para pre_dlss oraz post_dlss pozostają bez
zmiany treści i etapu. Świadectwo wcześniejszego łańcucha i relacja do późniejszej
geometrii są rozdzielone, a dotychczasowe correction_verified/gpu_link_verified
zachowują ścisłe znaczenie. Schema38 i camera API9 jawnie opisują ten podział.

Nowy producer_chain_verified wymaga odczytanego i poprawnego wejścia konkretnego
producenta, jednej próby, pełnego porównania oryginalnego replay i jego wyniku
z rzeczywistym tagged depth Evaluate, stałych, kamer i pixel mapping, stanów,
markerów/fence oraz tożsamości zasobu. producer_chain_gpu_link_verified dodaje
pełne potwierdzenie kamery SL. Późniejsze zmiany tego samego zasobu nie unieważniają
wcześniejszego dowodu, ale pozostają widoczne jako geometry_snapshot_relation2,
niezgodność starego świadectwa i pełna mapa różnic. Inny zasób: relation3 i brak
nowego dowodu z reason178. NaN/Inf lub depth poza[0,1] w dowolnym punkcie
producenta/replay/tag wykluczają nowy dowód (reason179). Nie identyfikujemy autora
różnic ani nie uznajemy niepełnego dziennika za kompletny dowód przyczynowości.

Kontrola pozycji używa tej samej reprezentacji co native: trzy int32 z current
GPU origin row38 przeliczone float32 *2^-17. SL musi być dokładnie równe temu
wynikowi. Pełna projekcja GPU/cb12 i osie/jitter/frame pozostają wymagane.
Nie podnosimy tolerancji dla translacji inverse; obserwowane błędy tej innej
reprezentacji zachowujemy jako diagnostykę. Wszystkie osie są zapisywane także
przy odrzuceniu. Hash bez dowodu obecności danego etapu ma null.

Odbiór wymaga nowych F8 na0.32.0, obejmujących broń z optyką i ruch. Reanaliza
zapisanych danych sprawdza matematykę i kryteria; nie zastępuje runtime nowego DLL.
Brak nowego bufora/shadera GPU lub hooka natywnego; dotychczasowe limity oraz
mechanizmy maski, włosów, pozy i atomowego zapisu pozostają zachowane.

## 0.33.0 — obsługa kolektora

Rejestracja sześciu zmiennych C++ następuje podczas ładowania DLL-ów, przez
kolejkę Mod Settings API 1. W pierwszej próbie callback `BaseInitialization`
uruchomił się po przetworzeniu skryptów i kolektor pozostał niegotowy. Po
przeniesieniu rejestracji w grze 2.5 i z Mod Settings 0.2.31 widoczna była
sekcja kolektora ze wszystkimi czterema klawiszami, interwałem 10 s i limitem
50 GB. Kolektor odebrał te wartości, a gra została zamknięta po teście menu.

Normalny pakiet JSON39 zachowuje obie pary RGB/depth, maski, dostępne rigi,
pozy, audyty i diagnostyczne obrazy wejścia głębi. Pole `trace` normalnego
przechwycenia ma `null` i `trace_status=omitted_by_capture_mode`. W trybie
diagnostycznym eksportujemy dziennik i dostępne nakładki DDS. Obserwator
hosta i techniczne odrzucenia odczytu zachowują dotychczasową politykę.

Tryb sekundowy używa zegara monotonicznego, a tryb 0 licznika klatek silnika.
Próbę wyboru finalnej klatki ograniczamy do
5 s od zgłoszenia, z ostatnią sekundą zarezerwowaną na finalne nagranie przy
braku próbki pozy. Oczekiwanie na finalny fence i markery ma oddzielne 5 s.
Wątek gry przyjmuje klawisze i próbuje rearm wyłącznie w aktywnej rozgrywce.
Kolektor odczytuje stan gracza, przywracania gry, menu i postęp zegara symulacji
przez SDK i metody RTTI. Komunikaty i `REC` korzystają z companion draw
`m_present` ograniczonego do `CRenderNode_RenderFinal2D`.

Próba lokalna objęła nowe zakresy ustawień, jedną próbę na numer klatki,
pomijanie terminów, dokładną granicę budżetu, odrzucenie pakietu większego
o bajt, anulowanie, kolejny udany zapis i kolejność publikacji względem
zmiany limitu. Sprawdzono też JSON39 obu trybów i rozmiary DDS. Odbiór
skrótów, menu pauzy, serii, timeoutów i widoczności komunikatów podczas
rozgrywki oraz kontrola obu RGB należą do dalszej próby w grze.

## Konfigurowalny zapis i zakres przechwycenia

Uzgodniony zakres na kolejny etap po 0.33.1. Dotyczy zwykłej rozgrywki
w Cyberpunku 2077 2.5. Wyniki prób wersji 0.34.0 opisano w
[dokumentacji integracji REDGraph](redgraph-integration.md#próby-użytkownika-w-grze-25--2026-11-25).

### Menu i żądania

F8 zgłasza pojedynczy zrzut, F10 uruchamia lub zatrzymuje serię, F11 anuluje
bieżącą próbę przed publikacją. Usuwamy akcję i pole przypisania F9. F8 i F10
korzystają z tych samych sekcji **Zapisywane dane** i **Diagnostyka** w Mod
Settings. Każde przyjęte żądanie zamraża wybór wyników, a następne żądania
serii stosują ostatnie zatwierdzone ustawienia. Limit miejsca nadal działa
według odrębnej reguły aktualizacji względem publikacji.

| Niezależne opcje danych | Wynik |
| --- | --- |
| RGB natywne, Głębia natywna, Maska NPC natywna | Trzy oddzielne opcje plików DDS w `pre_dlss/`. |
| RGB po DLSS, Głębia po DLSS, Maska NPC po DLSS | Trzy oddzielne opcje plików DDS w `post_dlss/`. |
| Adnotacje szkieletu 2D po DLSS | Bieżąca poza z rzutem dostępnych keypointów na obraz wyjściowy. |
| Adnotacje szkieletu 3D po DLSS | Bieżąca poza z pozycjami keypointów w świecie gry. „Po DLSS” określa domenę selekcji widocznych NPC. |

Wszystkie opcje diagnostyczne są domyślnie wyłączone. Domyślnie włączonych
jest sześć opcji obrazów i masek oraz 3D. Opcja 2D jest wyłączona. Po
wyłączeniu wszystkich wyników kolektor odmawia zrzutu lub rozpoczęcia serii
z komunikatem w grze i bez tworzenia pustych zrzutów.

| Niezależna opcja diagnostyczna | Wynik |
| --- | --- |
| Wejściowa głębia DLSS | `pre_dlss/dlss_input_depth.dds` i informacja o faktycznym wejściu Evaluate. |
| Audyt ModifyDepth | `pre_dlss/modify_depth_input.dds`, `pre_dlss/modify_depth_difference.dds`, zamrożone stałe GPU i wynik porównania. |
| Dziennik operacji na głębi | Węzły i zdarzenia w JSON z zakresem i ograniczeniami obserwacji. |
| Kontrola reprojekcji kamery | `camera_check.dds` i statystyki względem dostępnego zrzutu odniesienia. |
| Nakładka szkieletu po DLSS | `pose_check.dds` z potwierdzonymi kośćmi i konturem maski w rozdzielczości wyjściowej. |
| Surowa poza z grafu animacji | Próbki grafu, mapowanie i pełne powiązane definicje w `rigs/rig_*.json`. |
| Szczegóły weryfikacji skinningu | Palety, dowody powiązania pozy ze światem, próby drawów i przyczyny odrzuceń. |
| Szczegóły masek i właścicieli drawów | Szczegółowe mapowania drawów i pominięcia replay maski. |
| Surowe dane kamery renderera | Stałe GPU i Streamline oraz szczegóły kontroli kamery. |

Logi działania kolektora i narzędzia deweloperskie REDGraph pozostają
odrębnymi mechanizmami. Przełączniki dotyczą pakietu przechwycenia.

### Adnotacje i kontrakt zapisu

- Dla obu adnotacji NPC musi mieć co najmniej jeden jednoznaczny piksel
  końcowej maski po DLSS. Od 0.36.17 skinning obserwuje kandydatów frustum
  z uzbrojenia wstępnej próby i rejestracji obserwacji, także zasłoniętych.
  NPC widoczny dopiero w klatce końcowej może mieć pełną pozę; jeżeli jest
  poza zbiorem obserwacji, pozostaje jawny brak. Natywne RGB, głębia i maska
  mają własne opcje zapisu. Adnotacje
  szkieletu i nowa selekcja pozy według maski natywnej są poza etapem.
- Keypointy reprezentują bieżącą animację z potwierdzonych próbek skinningu
  tej samej klatki i widoku. Zachowujemy NPC ID, źródłowy komponent, nazwy,
  hierarchię i statusy. Zgodność palety, powiązanie ze światem i obsługa
  konfliktów pozostają wymagane. Ciało i głowa zachowują swoje hierarchie.
  Braki mają `null` z przyczyną. Pełne definicje rigów zapisuje wyłącznie
  opcja surowej pozy.
- Dla 3D zapisujemy pozycje kości w układzie świata gry oraz pozycję
  i orientację kamery renderującej raz na klatkę. Dokumentujemy konwencję
  osi i macierzy. Przeliczenie punktów do układu kamery pozostaje na etap
  offline. Dla 2D używamy potwierdzonej projekcji wyjściowej bez jittera.
  Gdy jej brakuje, 2D ma `null` z przyczyną, a poprawne 3D pozostaje
  dostępne. Jeśli kamera 3D jest niedostępna, jej status jest jawny,
  a potwierdzone pozycje świata pozostają dostępne.
- Jeżeli 2D i 3D są wybrane razem, współdzielą obliczone pozycje i jeden
  wpis keypointu. W 2D zapisujemy ułamkowe współrzędne pikselowe, z początkiem
  w lewym górnym rogu, wymiarami obrazu i statusem punktu poza kadrem lub
  za kamerą. Geometryczny rzut na obraz po DLSS ma ograniczenia temporalne.
  Widoczność NPC według maski nie wyznacza widoczności pojedynczego stawu.
- `capture.json` w nowym schemacie zawiera źródło żądania, wersje, klatkę,
  widok, wybór wyników, faktyczne pliki i statusy. Rozróżnia opcję wyłączoną,
  żądany wynik niedostępny oraz wynik zapisany. Zachowuje formaty, wymiary,
  mapowanie etykiet masek i zwięzłe dowody wymagane do interpretacji
  wybranych danych. Usuwamy rozróżnienie `capture_mode` zwykły/diagnostyczny.
  Sąsiednie pliki starszych schematów nadal wchodzą do budżetu.

#### Pełny szkielet animowany 0.36.16

- Jeżeli użytkownik wybrał zapis szkieletu 2D lub 3D, każdy NPC wykryty
  w końcowej masce po DLSS musi mieć potwierdzoną pozę całego ciała tej
  samej klatki. Brak choćby jednej wymaganej kości anatomicznej, na przykład
  dłoni lub stopy, odrzuca zrzut. Kompletność dotyczy anatomii ciała,
  w tym palców, i nie wymaga technicznych węzłów takich jak `Trajectory`
  czy uchwyty broni. Odwzorowanie anatomii dokumentujemy dla faktycznych
  źródeł animacji i wariantów rigów. Brak rozpoznania układu kości jest
  brakiem potwierdzenia kompletności.
- Zasłonięcie części ciała i położenie stawu poza kadrem nie zmniejszają
  zakresu wymaganej pozy. Współrzędne 3D pozostają wymagane. W 2D położenie
  poza kadrem lub za kamerą ma osobny status. Brak potwierdzonej projekcji
  całej klatki uniemożliwia zapis wybranej adnotacji 2D.
- Odrzucenie następuje przed utworzeniem katalogu i zapisaniem któregokolwiek
  pliku zrzutu. Log zawiera przyczynę, ID NPC oraz brakujące punkty, o ile
  udało się określić ich zakres. F10 liczy odrzuconą próbę i kontynuuje serię.
  Klatka bez wykrytych NPC może mieć poprawną pustą listę szkieletów.
  Kontrola kompletności pozy działa tylko przy wybranym zapisie adnotacji
  2D lub 3D. Ocena ubytków sylwetki i ciał pominiętych przez maskę nadal
  należy do kwalifikacji offline.
- JSON50 opisuje aktualnie rozpoznawany standardowy humanoidalny rig z 71
  nazwami. Wymaga 66 punktów anatomicznych, w tym palców, i jawnie wyróżnia
  kości techniczne i komponenty uzupełniające. Przebiegi mogą udostępnić
  tylko część palety. Dodatkowe punkty pochodzą ze stabilnej nazwanej
  pozy wejściowej tego samego skinningu po wyborze wersji i weryfikacji
  powiązania ze światem. Status `available_from_matched_skinning_input`
  rozróżnia takie punkty od bezpośrednio sprawdzonych macierzy GPU.
  Szkielet nierozpoznanego typu powoduje odrzucenie wybranej anotacji.

#### Obserwacja kandydatów 0.36.17

- Skinning obserwuje sumę dwóch zbiorów wyznaczonych przez istniejący
  konserwatywny filtr frustum: kandydatów przypiętych do klatki wstępnej
  oraz aktualnych kandydatów odczytanych na wątku gry przy rejestracji
  obserwacji. Filtr uwzględnia niepewne bounds i postacie zasłonięte.
  Skład zbioru zostaje zamrożony na czas przechwycenia.
- Przed rozpoczęciem obserwacji przypinamy rzeczywiste, załadowane komponenty
  animowane kandydatów. Surowy graf root ma nadal zakres maski wstępnej.
  Rejestracja zasłoniętego NPC nie wymaga otrzymania jego próbki przed
  uzbrojeniem klatki końcowej. Dalsza selekcja i odczyt statycznych rigów
  wynikają z końcowej maski po DLSS. Zapis kości i kontrola 66 punktów
  obejmują wyłącznie końcowo widoczne NPC.
- JSON51 i log rozróżniają zbiór obserwacji, ID widoczne w klatce wstępnej,
  nowo widoczne NPC objęte obserwacją oraz widoczne poza zbiorem. Zapis
  obejmuje również wyniki rejestracji ID i źródeł. NPC spoza obserwacji
  albo z brakującą wymaganą kością wciąż odrzuca cały zrzut przy wybranym
  2D lub 3D. Zachowujemy budżety CPU i GPU, timeouty oraz atomowy zapis.

### Warunkowe wykonanie

- Żądanie wyznacza sumę zależności zaznaczonych wyników osobno dla klatki
  wstępnej i końcowej. Wstępna klatka jest potrzebna przy obserwacji animacji
  i dostarcza widoczność po DLSS na potrzeby diagnostyki oraz wyboru root
  surowego grafu. Skinning obejmuje szerszy zbiór kandydatów. Sam eksport
  maski, obrazu lub diagnostyki głębi zaczyna od klatki
  końcowej. Kopie pikseli RGB, audyty kamery i nakładki nie są częścią
  klatki wstępnej.
- Natywna maska wymaga replay i natywnej głębi. Maska po DLSS wymaga ponadto
  głębi po DLSS i odwzorowania etykiet z kontrolą głębi. Pozy oraz nakładka
  szkieletu wymagają widoczności po DLSS. Samo 3D pomija projekcję keypointów,
  a nakładka potrzebuje pikseli RGB po DLSS. Kamera dla współrzędnych 3D
  i właściwa projekcja 2D mają odrębne wymagania od audytu wejść głębi.
- Surowy graf animacji i dowód skinningu mają osobne okna obserwacji.
  Eksport keypointów wymaga dowodu skinningu, a eksport samej surowej pozy
  wymaga grafu i powiązanych rigów. Nakładki, pełne raporty i porównanie
  reprojekcji uruchamiają wyłącznie potrzebne obliczenia. Reprojekcja
  wykorzystuje kamerę i głębię wyjściową oraz RGB do nakładki i zachowuje
  odniesienie tylko dla włączonej opcji.
- Host ma rozdzielić żądania maski, kamery, odczytu wejścia DLSS, audytu
  producenta ModifyDepth i jego dziennika. Dziennik zachowuje identyfikację
  obserwowanego zasobu i markerów, a pełny eksport audytu obrazu ma własny
  opis odczytu. Rozdzielenie dotyczy też rezerwacji i kopiowania danych, nie
  tylko warunków serializacji. Zachowujemy dowody zasobów, kolejności
  submission, klatki, widoku, markerów i fence wymagane przez aktywne etapy.
- Dane pośrednie pozostają w pamięci, także gdy ich eksport jest wyłączony.
  Bufory GPU zwalniamy przez istniejący mechanizm `retire`. Lista plików
  przed zapisem zawiera wyłącznie wybrane dostępne wyniki i manifest. Limit
  1–5000 GB (domyślnie 50 GB), sprawdzenie wolnego miejsca i atomowa publikacja
  obejmują pełny pakiet z diagnostyką. Zachowujemy timeouty i anulowanie.

### Eksperymentalne ID z oryginalnego GBuffer — 0.36.2

Niezależna opcja **Experimental renderer ID (native)** włącza dodatkowy
cel etykiet na czas wybranej klatki. Etykiety pochodzą z rozpoznanych
zakresów instancji rzeczywistego wywołania. Samodzielna próba może zapisać
manifest i natywną teksturę ID bez odtwarzania geometrii, kopii RGB
i głębi oraz bez klatki wstępnej. Równolegle zaznaczone wyniki zachowują
swoje dotychczasowe zależności.

Eksport oznaczamy jako częściowy. Nieznanych właścicieli zachowujemy jako
`UINT32_MAX`. Warianty poza kwalifikacją zachowują oryginalny potok gry
i są raportowane jako pominięte. Kontrole grafu, czasu życia zasobów,
zgodności klatki i odczytu pozostają wymagane. [Integracja i próba](redgraph-integration.md#0362--cvdc43--eksperymentalne-id-w-gbuffer)

W 0.36.3 manifest JSON45 zapisuje powody pominięć dla potwierdzonych
NPC, znanego tła i nieznanych właścicieli, także bez zapisanej maski ID.
Dokładne kombinacje właścicieli pozwalają zsumować drawy raz. Każda
grupa wariantu zawiera dostępne identyfikatory shaderów i sesyjny
identyfikator potoku. Limity są raportowane osobno z progiem i liczbą
zdarzeń. Ucięcie szczegółów pozostawia pełne sumy. [Integracja diagnostyki](redgraph-integration.md#0363--cvdc44--diagnostyka-pominięć-id-renderera)

Od 0.36.4 bufor 1 MiB przechowuje tylko zapisane etykiety instancji.
Widoki wejścia IA współdzielą obszar adresowy poprzedzający pierwszą
instancję, a oryginalny draw zachowuje swój indeks startowy. JSON46
udostępnia rozmiar faktycznie zapisanych etykiet, koszt uniknięty
dzięki pominięciu prefiksów oraz liczbę widoków przekraczających
pojemność pustego bufora. [Integracja bufora](redgraph-integration.md#0364--cvdc45--bufor-etykiet-instancji)

Od 0.36.5 eksperymentalne ID dopuszcza przebiegi GBuffer z pojedynczym
`WaveActiveBitOr` na 32-bitowej wartości w PS SM 6.0. Sprawdzamy instrukcję,
jej deklarację i flagę modułu DXIL oraz dotychczasowe warunki potoku.
W tej klasie wykluczone pozostają `discard`, pozostałe operacje wave
i quad, efekty uboczne UAV oraz wymuszona wczesna głębia. Oryginalny PS
zachowuje operację wave i jej przepływ sterowania.
[Porównanie na GPU](redgraph-integration.md#0365--cvdc46--waveactivebitor-w-gbuffer)

Od 0.36.6 eksperymentalne ID obejmuje też kwalifikowane nieblendowane
rysowania włosów w `Hair_Opaque`. Wymagamy zgodnego węzła grafu, układu
czterech celów GBuffer, oryginalnego `SV_DepthLessEqual` i oryginalnego
stencil EQUAL bez zapisu stencil. Nowy cel ID działa w oryginalnym
rysowaniu, z zachowaniem `discard` i testu głębi. Kwalifikacja wynika z
DXIL i stanu potoku. Blending i przebiegi pomocnicze pozostają wyłączone.
[Warunki i test na GPU](redgraph-integration.md#0366--cvdc47--nieblendowane-włosy-w-natywnym-id)

Od 0.36.7 druga kwalifikacja w `Hair_Opaque` obejmuje przebiegi
`hair_proxy` bez `discard`, z `SV_ClipDistance` po stronie VS
i stencil ALWAYS bez zapisu stencil. Pozostałe warunki DXIL, potoku
i grafu są wymagane. Wariant zachowuje oryginalną geometrię, głębię
oraz testy i stan DSV.

**Experimental renderer ID (Post-DLSS)** osobno włącza zapis
`post_dlss/npc_renderer_id.dds`. Obliczenie wymaga natywnego ID oraz
obu głębi z tej samej klatki. Gdy wybrano tylko ID po DLSS, natywne
ID i obrazy głębi służą obliczeniu. Zapis tych obrazów zależy od ich
własnych przełączników. Etykiety są przenoszone bez interpolacji według
dotychczasowego mapowania maski klasycznej. Dodatnia etykieta jest
zachowana przy zgodnej głębi. Niezgodność daje `UINT32_MAX`, podobnie
jak nieznany właściciel w pikselu źródłowym. JSON47 zapisuje oddzielnie
dostępność, odrzucenia głębi i liczniki etykiet. Wynik pozostaje
częściowym odwzorowaniem o wymiarach wyjścia, z temporalną rekonstrukcją
DLSS poza zakresem walidacji.

Od 0.36.8 JSON48 uzupełnia pominięte warianty ID o `pipeline_rejection`.
Pole zawiera listę niespełnionych warunków oraz maski odczytu i zapisu
stencil i operacje obu ścian z oryginalnego PSO. Zapis obejmuje także
tryb porównania, jakość próbkowania i liczbę elementów wejścia.
`null` sygnalizuje brak świadectwa odrzucenia PSO dla danego wpisu.
Dane są dostępne przy każdym przechwyceniu ID, również gdy nie powstała
tekstura etykiet. Warunki dopuszczania wariantów zachowują reguły 0.36.7.

Od 0.36.9 kwalifikowany `hair_proxy` może zapisywać stencil podczas
oryginalnego rysowania ID. Potok wymaga maski odczytu `0xE0` i pełnej
maski zapisu `0xFF`. Obie ściany mają porównanie ALWAYS, KEEP przy
niepowodzeniu testu stencil lub głębi i REPLACE przy powodzeniu. Wariant
zachowuje operacje, DSV i dynamiczny `StencilRef` wywołania. Klasa jest
rozpoznawana według DXIL, stanu potoku i węzła grafu.

Od 0.36.10 limit 1024 dotyczy wariantów ID przyjętych do cache po
zgłoszeniu z rzeczywistego rysowania w przechwytywanej klatce. Opisy
oryginalnych PSO mają osobny budżet 48 MiB i współdzielą identyczny
bytecode. Przy pełnym cache można ponownie wykorzystać miejsce po
zakończonym odrzuceniu lub po wariancie, którego ostatnie użycie
potwierdza ukończony fence. Zachowany opis pozwala ponownie przygotować
usunięty wariant. Przekroczenia obu limitów pozostają widoczne w JSON48.

Od 0.36.11 wariant `hair_proxy` z `SV_ClipDistance` i stanem stencil
ALWAYS/REPLACE z 0.36.9 może mieć również pojedynczą instrukcję
`discard` w PS. Fragment odrzucony przez oryginalny shader zachowuje
poprzedni stencil i etykietę ID. Kwalifikacja według DXIL, stanu potoku
i `Hair_Opaque` zasila natywne ID i jego odwzorowanie po DLSS z istniejącą
kontrolą głębi.

Od 0.36.12 wybranie natywnego ID lub ID po DLSS uruchamia w zwykłej
rozgrywce przygotowanie wariantów PSO obserwowanych na rzeczywistych
rysowaniach indeksowanych głównego widoku. Wspólny worker nadaje pierwszeństwo
żądaniom z przechwytywanej klatki oraz wariantom o stanie stencil typowym
dla włosów. Przygotowanie jest ograniczone budżetem i nie wstrzymuje drawu.
Potok pojawiający się po raz pierwszy podczas zrzutu nadal może zostać
zgłoszony z tej klatki. Oczekiwanie pozostaje widoczne w diagnostyce.

Od 0.36.13 rejestr RTV i DSV przypisuje obserwowany widok do zakresu
i generacji żywej sterty danego urządzenia. Wygaśnięcie sterty pozwala
odzyskać wpisy, a ponowne użycie adresu wymaga nowej obserwacji widoku.
Jeżeli kopia pochodzi z nieznanego źródła, opis celu staje się nieznany.
W JSON49 `native_renderer_id.diagnostics.bindings` podaje szczegółowe
przyczyny braku wiązania i liczniki według właściciela. Obejmuje stan
rejestru przy uzbrojeniu i zaplanowaniu kopii wynikowej, także gdy obrazy
ID nie są dostępne. Zapis po DLSS nadal wymaga natywnej maski ID tej
samej klatki i istniejącego sprawdzenia głębi.

Od 0.36.14 opcja **Skip capture if a selected renderer ID mask is missing**
w sekcji **Diagnostics** domyślnie jest wyłączona. Po włączeniu kolektor
sprawdza obecność wybranych wyników ID po odczycie klatki końcowej. Dla
każdego brakującego wybranego wyniku zapisuje powód w logu i pomija zapis
całego zrzutu, w tym manifestu. Dotyczy F8 i F10. Trwająca seria kontynuuje
następne próby, a podsumowanie liczy odrzucone zrzuty jako `rejected`.
Przy wyborze wyłącznie ID po DLSS wersja natywna pozostaje jego wewnętrzną
zależnością. Pusta treść istniejącej maski i ubytki sylwetki podlegają
późniejszej kwalifikacji offline.

Od 0.36.15 zapis ID obejmuje czterocelowy GBuffer z pojedynczym
warunkowym `discard` w bloku wejściowym PS SM 6.0 przed pojedynczym
`WaveActiveBitOr(i32)`. Dopuszczenie wymaga sprawdzonego PSO z D32S8,
GREATER_EQUAL i symetrycznym stencil ALWAYS z KEEP lub REPLACE przy
powodzeniu. Wariant zachowuje oryginalne rysowanie i zapisuje osobną
etykietę. Wybór shadera wynika z cech DXIL i PSO. Zasady odwzorowania
etykiet po DLSS i kwalifikacji próbek offline pozostają takie jak dla
pozostałych nieblendowanych klas GBuffer.

#### Izolacja obserwacji skinningu 0.36.18

- Wynik GPU i rozwiązana poza wymagają zgodnego frame, pierwszego drawu,
  wersji CPU, generacji właściciela i epoki obserwacji. Niejednoznaczny
  dowód pozostaje niedostępny.
- Anulowanie unieważnia obserwacje poprzedniej epoki. Zapisy błędów i
  przepełnień są przypisane do epoki, a przypięte uchwyty źródeł animacji
  zwalniamy pasywnie na wątku gry po zakończeniu aktywnych kopii.
- Rejestrujemy poprawne i jednoznaczne źródła animacji niezależnie od
  wadliwych komponentów. Równoważny duplikat jest współdzielony, a
  konflikt wyklucza dany wskaźnik komponentu. Niepełna wymagana poza
  widocznego NPC nadal odrzuca zrzut. Log podaje przyczynę per źródło,
  a JSON52 w diagnostyce skinningu zawiera `watch_epoch` i
  `source_registration_rejections`.
- Osiągnięcie limitu 8 MiB listy diagnostycznej drawów właścicieli
  oznacza obcięcie tej listy. Zbieranie dowodów pozy i jego osobne
  budżety 64 MiB działają dalej.

#### Kontrola zasłonięcia etykiet ID 0.36.19

- Kwalifikowane oryginalne rysowanie zapisuje etykietę instancji oraz
  bity `SV_Position.z` w dodatkowym celu `R32G32_UINT`. Zachowujemy
  oryginalne wyjścia GBuffer, discard, test i zapis głębi oraz stencil.
  Dopuszczenie PS z `SV_DepthLessEqual` wymaga udowodnienia, że zapisuje
  dokładnie składową Z wejścia `SV_Position`.
- Natywna maska ID wymaga wewnętrznego odczytu pełnej głębi geometrii
  tej samej klatki także przy wyłączonej opcji jej zapisu. Każda dodatnia
  etykieta przechodzi kontrolę zgodności z głębią sceny w odwróconej
  konwencji Z. Obowiązuje tolerancja `max(4 ULP(scene_depth), 1e-8)`.
  Przy niezgodności lub niepoprawnej głębi etykieta staje się
  `UINT32_MAX` (niepewny właściciel). JSON53 zachowuje liczniki osobno
  dla zgodności, bliższej geometrii, dalszej geometrii i błędnej głębi.
- Pliki obu masek ID zachowują `R32_UINT`. Maska po DLSS korzysta ze
  zweryfikowanych natywnych etykiet oraz dotychczasowej kontroli
  przenoszenia z głębią po DLSS. Głębia fragmentu jest daną roboczą.
  Zasłanianie przez materiały przezroczyste i rozróżnienie powierzchni
  o głębi zgodnej w granicach tolerancji pozostają ograniczeniami metody.
- Budżety skinningu CPU hosta, GPU hosta i kopii kolektora wynoszą
  po 256 MiB. Budżet zasobów celu ID i jego odczytu wynosi 192 MiB.
  Przy przepełnieniu wymaganego dowodu skinningu odrzucamy cały zrzut.
  Log podaje wykorzystanie hosta i kolektora, limity, epokę oraz
  oddzielne przyczyny w hoście i pierwszą lokalną przyczynę w kolektorze.
  Pozostałe warunki kompletności i atomowego zapisu obowiązują dalej.

#### Kontrola tożsamości głębi i budżetów skinningu 0.36.20

- Host cvdc.59, renderer ID API3, skinning API14, JSON54. Dwa nowe
  wpisy API ID rejestrują źródło natywnej głębi i zwracają wynik dowodu.
  Odczyty etykiet API1 i par API2 zachowują swój kontrakt.
- Wymagamy jednoznacznego pre node i post node w zatwierdzonym łańcuchu
  submission typu1. Wszystkie instrumentowane węzły ID muszą należeć
  do wcześniejszych grup niż pre. Przy powtórnym sprawdzeniu grafu
  zachowujemy tę samą sygnaturę i zbiór węzłów. Kolektor rejestruje
  rzeczywiste źródło natywnej głębi w momencie nagrywania jego kopii.
- Identyfikator DSV zapisujemy dla każdego udanego instrumentowanego
  drawu, w tym tła i nieznanych właścicieli. Obserwacja deskryptora i jego
  prywatna kopia są chronione przed równoległym nadpisaniem. Porównanie
  identyfikatora źródła z całym zbiorem drawów dopuszcza maskę tylko przy
  jednym zgodnym zasobie i zweryfikowanym odczycie GPU. Niezgodność
  powoduje brak obu wyników ID, z przyczyną `depth_resource_proof`.
  Jeżeli włączono odrzucanie brakujących masek ID, odrzucamy cały zrzut.
- Rezerwacja GPU skinningu następuje po kontroli drawu, właściciela,
  wiązania, stanu zasobu i potoku kopii. Obciążenie wynika z informacji
  alokacyjnej urządzenia dla obu committed buffers. Przekroczenie budżetu
  przez zakwalifikowany draw odrzuca zrzut. Bufory już nagrane zachowują
  rezerwację do wykonania rzeczywistego Release po fence. Limit 256 MiB
  obejmuje również zasoby oczekujące na zwolnienie.
- Zamknięcie okna obserwacji synchronizujemy z rezerwacjami i publikacją
  błędów tej epoki. Czytelnicy rozpoczęci wcześniej mogą pasywnie
  dokończyć i zwolnić swoje wcześniejsze rezerwacje. Po zamknięciu nie
  rezerwują nowych danych ani nie zmieniają wyniku przechwycenia.
- Log i opcjonalna diagnostyka skinningu zapisują wykorzystanie GPU
  łącznie z pamięcią oczekującą na zwolnienie, liczniki błędów alokacji, mapowania,
  informacji o alokacji i przygotowania potoku. Pierwszy błąd wskazuje
  rzeczywistą klatkę, draw, powód i HRESULT, gdy API go przekazało.
  Kolektor rozlicza również pojemności wektorów skopiowanego skinningu.

#### Walidacja głębi przy VRS i tożsamość tokenów DLSS 0.36.21

- Dodatni tag ID z oryginalnego MRT zachowujemy, gdy ważne wartości
  głębi fragmentu i sceny są zgodne w dotychczasowej tolerancji lub
  niezależna maska replay po natywnym GPU resolve potwierdza dokładnie
  tę samą etykietę w tym samym pikselu. VRS może nadawać kilku pikselom
  wspólne `SV_Position.z`, podczas gdy DSV zachowuje indywidualną głębię.
  Brak, inna lub niejednoznaczna etykieta replay oraz niepoprawne wartości
  głębi pozostawiają niepotwierdzony tag jako `UINT32_MAX`. Nie przenosimy
  etykiet z replayu do pikseli bez dodatniego tagu ID.
- Przy wyborze dowolnej maski ID obliczamy także natywną maskę replay
  jako zależność walidacji. Jej zapis, odwzorowanie replay po DLSS,
  odczyt rigów i skinning pozostają zależne od swoich opcji. Kontrole
  źródła DSV, grafu, markerów GPU, fence, rozmiarów i limitów obu masek
  obowiązują przed użyciem dowodów. Po DLSS nadal sprawdzamy każdy
  dodatni przenoszony piksel z głębią wyjściową.
- JSON55 `native_depth_validation` zachowuje sumę zaakceptowanych
  pikseli w `matched_pixels`, rozdzielając `direct_depth_matched_pixels`
  i `replay_confirmed_pixels` oraz kierunek pierwotnej różnicy. Pozostałe
  odrzucenia zachowują przyczyny. Maski pozostają częściowym dowodem.
- Camera API11 wiąże SetConstants i EvaluateFeature przez dwie pasywne
  obserwacje udanej fabryki `slGetNewFrameToken` z ustalonych callsite
  gry 2.5 i identyczny jawny numer klatki. Każda obserwacja musi
  potwierdzić faktycznie przekazany token, stabilność numeru, generację
  puli oraz brak niejednoznacznego nadpisania podczas oryginalnego
  wywołania. Nie wywołujemy metod FrameToken ani nie odczytujemy jego
  prywatnego układu. Zachowujemy dotychczasowe kontrole camera GPU,
  listy, viewportu, tagów, tożsamości zasobów i projekcji bez jittera.
- Kolektor wymaga jednego Evaluate. Rozpoczęte i zakończone modyfikacje
  stałych/tagów mają ograniczoną obserwację z generacją okna; stare
  wywołania nie mogą niejawnie potwierdzić nowej próby. Przez oryginały
  API nie utrzymujemy własnej blokady. Niezweryfikowana projekcja
  nadal odrzuca zrzut przy wymaganiu 2D. JSON55 i log zapisują numery
  klatek tylko z potwierdzonej fabryki, wynik Evaluate, liczbę prób,
  statusy obserwacji tokenów i dokładny powód odrzucenia.

#### Rejestr deskryptorów i właściciele statycznego wyposażenia 0.36.22

- Rejestr RTV/DSV rezerwuje pojemność rzeczywistych obserwowanych stert,
  do 1 048 576 slotów na każdy typ i 4096 stert łącznie. Zapis i kopia do
  zarezerwowanego slotu nie wymagają dodatkowego wpisu w globalnej mapie.
  Zwolnienie sterty odzyskuje jej pojemność, a zwolnienie zasobu unieważnia
  wszystkie jego opisy oraz kopie. Mod nie przypina zasobu na cały czas sesji.
  JSON56 `descriptor_tracking` podaje `allocated_slots`, `live_entries`,
  wykorzystanie szczytowe i powody ograniczeń. Limit wpisów dotyczy
  nieprzyjętych stert przekraczających pojemność danego typu.
- Przy rzeczywistym OM zapisujemy powiązanie widoku DSV oraz rewizje
  oryginalnych deskryptorów. Hair stencil i audyt ModifyDepth korzystają
  z tego konkretnego, nadal żywego powiązania. Przy prywatnym replay
  przywracamy zamrożone deskryptory ID bieżącej klatki lub wymagamy
  zgodności rewizji wszystkich oryginalnych RTV/DSV aż do przywrócenia OM.
  Nieznana sterta, nieobserwowany wpis, zmiana rewizji i brak zgodnego
  dowodu oznaczają jawne pominięcie przebiegu.
- Rejestr właścicieli obejmuje także statyczne `entMeshComponent`,
  niezależnie od nazwy siatki, shadera i limitu subskrypcji mesh proxy.
  Wymagamy zaobserwowanego SetupRenderProxy, audytowanego callsite
  CreateRenderingProxy gry 2.5, tego samego komponentu, wątku i bufora
  init podczas konstruktora oraz zgodnego aktualnego właściciela encji.
  Destruktor zeruje tożsamość generacji. Przypisanie NPC nadal wymaga
  zgodności z rzeczywistym zakresem instancji i docelowym zbiorem NPC.
  Statyczne wyposażenie nie inicjuje dowodów palety ani world skinningu.
  Maski natywna i post wykorzystują rozszerzony wspólny rejestr.

#### Przygotowanie PSO, oprawki, LOD i przezroczystość 0.36.23

- Asynchroniczny worker przygotowuje potoki ID postaci również od rejestracji
  źródłowego PSO. Faktyczny układ wejścia skinningu wyznacza priorytet
  przygotowania. Źródła zarejestrowane przed włączeniem obserwacji mogą wejść
  do ograniczonej kolejki. Zachowane są osobne limity zleceń i cache,
  priorytet aktywnego zrzutu oraz zwalnianie wyłącznie po bezpiecznym fence.
  JSON57 wiąże stan przygotowania z sesyjnym ID PSO i rzeczywistymi próbami
  stage. Zachowuje pochodzenie zlecenia, odmowy, momenty kompilacji,
  usunięcia z cache, liczbę gotowych i wykonanych instrumentowanych drawów.
- Przy niegotowym wariancie NPC kolektor może ponowić finalną próbę maksymalnie
  dwa razy w pierwotnym terminie wyboru klatki. Przy wymaganej pozy lub surowej
  obserwacji ponowienie zaczyna od nowej próby wstępnej po pełnym wygaszeniu
  poprzedniej obserwacji, z nowym zbiorem i epoką. Nie przenosi obrazów ani
  pozy ze starej próby. JSON i log zapisują numer porzuconej klatki.
- Replay dopuszcza ogólną klasę nieblendowanych, pełnoekranowo związanych
  potoków GBuffer z rzeczywistym układem instancji, clip distance i PS
  zawierającym WaveActiveBitOr bez discard, UAV, SV_Depth i SV_Coverage.
  Zachowuje oryginalny VS/PS i testuje głębię w prywatnym DSV. Wymaga
  potwierdzonego węzła typu 1 przed kopią native, stanu OM, tożsamości PSO
  i DSV zgodnego z rzeczywistym zasobem głębi native oraz dotychczasowych
  kontroli grafu, viewportu, topologii, zapytań i przywracania stanu.
  Wynik A/B na GPU dla dwóch rzeczywistych par jest pozytywny.
- Diagnostyka fragmentów ID v3 odróżnia nienadpisany piksel od oryginalnego
  tagu tła przez sentinel w drugiej składowej celu ID. JSON57 opisuje dla
  każdego NPC różnice względem natywnego replay, zgodność głębi tła,
  powtarzalność różnic przy przesunięciach 63, 64 i 65 pikseli w obu osiach,
  oraz liczbę przeniesionych zer po DLSS. Znaczenie etykiet i tolerancje
  głębi pozostają zachowane. Reguła nie wypełnia ubytków powstałych przez
  dithering przy zmianie LOD ani temporalną rekonstrukcję obrazu.
- Uzgodniona reguła dla przezroczystych szkieł uznaje ich widoczną geometrię
  za część NPC niezależnie od przezroczystości. Zapisujemy oddzielne obserwacje
  przypisanych zakresów w grupach Transparents i HologramDepth_and_Distortion,
  związania oraz tożsamości DSV i jego jawnie obserwowanego stanu. Wykonanie
  kompozycji masek na tej podstawie jest jeszcze niepotwierdzone. Wymaga
  osobnego testu pokrycia, głębi i zasłonięcia przy rzeczywistym DSV
  transparent, dowodu synchronizacji oraz sprawdzenia przenoszenia po DLSS.
  Distortion z zapisami UAV pozostaje poza replay. Konflikt właścicieli
  wymaga jawnego statusu niepewności.

#### Kwalifikacja materiału, widoczność i cykl życia PSO 0.36.24

- Host cvdc.63, mask API9, renderer ID API5, prewarm API3 i JSON58.
  Dopuszczenie GBuffer wymaga rzeczywistych masek zapisu materialnych
  celów RTV, zgodnych z niezależnym lub współdzielonym blend state.
  Wyłączone zapisy oraz sam zapis velocity nie potwierdzają pokrycia.
  Przebieg bez zapisów koloru i głębi nie może utworzyć etykiety replay.
  Dzielenie drawu wymaga domkniętego zakresu instancji, rate 1 dla
  wszystkich strumieni per-instance i braku semantyki SV_InstanceID.
- Klasę replay rozszerzono o czterocelowy GBuffer z audytowanym discard
  przed WaveActiveBitOr i trzycelowy GBuffer bez discard. Kwalifikacja
  obejmuje rzeczywisty DXIL, stan potoku i wiązania drawu. Zachowuje
  oryginalne VS/PS, graf, tożsamość głębi i test stencil.
- Mapa etykiet native obejmuje wszystkich zarejestrowanych NPC w chwili
  uzbrojenia. Obserwacja animacji ma osobny konserwatywny zbiór, obejmujący
  niepewne, statyczne i morph komponenty. Rzeczywiście potwierdzony NPC
  spoza mapy i nieustalony typ encji mają status nieznanej etykiety.
  Korzystanie z cache typu encji podczas renderowania jest pasywne.
  Budżety map, rejestracji źródeł, kopii CPU/GPU i pinów obowiązują
  również przy poszerzonym zbiorze. Przekroczenie odrzuca zrzut.
- Wymagane adnotacje dotyczą sumy widocznych NPC z replay post i ID post,
  gdy wybrano odpowiednią maskę ID. W przypadku ID native z adnotacjami
  obliczamy widoczność ID post wewnętrznie. Każdy dodatni piksel ID musi
  przejść kontrolę głębi. Zbiór zasila pobranie rigów, eksport, nakładkę
  i walidację pełnej pozy. Brak wymaganych kości odrzuca cały zrzut.
- Worker niezależnie przygotowuje analizę replay i warianty ID. Retry
  obejmuje oczekiwanie NPC oraz przejściowe ograniczenia kolejki i wpisów,
  z dotychczasowym terminem i maksymalnie dwoma ponowieniami. Dziennik
  rozróżnia terminalne przyczyny i oczekiwanie. Przy wymaganej pozie
  retry korzysta z nowej obserwacji wstępnej i epoki skinningu.
- Źródłowy PSO ma własny marker generacji i obserwatora życia. Wygasłe
  wpisy odzyskujemy wraz z kopiami źródłowymi po wygaszeniu workera,
  a obiekty używane przez GPU przechodzą przez retire. Odczyt metadanych
  głębi dotyczy rzeczywiście związanego obiektu PSO. Przejściowy limit
  klonów zachowuje opis żywego źródła do późniejszego replay. Nie obcinamy listy
  właścicieli ani źródeł po osiągnięciu limitu.
- JSON58 zachowuje macierz rozbieżności etykiet w domenach raw, resolved
  i post, w tym konflikty dodatnich właścicieli i niejednoznaczność replay.
  Diagnostyka transparent v2 zachowuje status grafu, liczby węzłów,
  maski zapisu RTV, flagi draw/range, zakres widoku i powód braku dowodu
  stanu DSV. Kompozycja szkieł nadal wymaga osobnego dowodu D32.


#### Pokrycie depth prepass, zakres watch i diagnostyka ditheringu 0.36.25

- Host cvdc.64, mask API10, coverage diagnostic API1 i JSON59. Rozszerzenie
  3RT discard + WaveActiveBitOr zachowuje audyt DXIL i oryginalny VS/PS,
  materialne zapisy RTV, bezpieczny podział instancji, graf i DSV.
- Klasa `depth_only_class` dopuszcza 0RT, GE, zapis całej głębi i znane
  operacje stencil ALWAYS, które nie warunkują pokrycia, z zachowaniem
  discard. Wymaga jednoznacznego DepthPrepass w zatwierdzonym grafie
  przed kopią native, jawnie zaobserwowanego stanu DEPTH_WRITE subresource,
  żywego DSV i jego zgodności z końcowym zasobem native. Potwierdza
  geometryczne pokrycie w domenie głębi. Dowód materialnego RGB pozostaje
  niezależny. Zakres blended pozostaje obserwacją diagnostyczną.
- Rejestracja animacji obejmuje sumę kandydatów obu przybliżonych frustum,
  jednoznacznie widocznych ID oraz rzeczywistych właścicieli drawów
  klatki wstępnej. Wymaga zgodności ID i generacji rejestracji. Przy
  `outside_candidate_observation` wolno raz ponowić próbę z brakującymi
  tożsamościami, ze świeżą klatką wstępną oraz nową epoką. Retry wariantów
  PSO zachowuje priorytet, obydwa mechanizmy wspólny limit dwóch retry i
  pierwotny termin. Do eksportu trafia wyłącznie wymagany zbiór końcowo
  widocznych NPC z dotychczasową kontrolą kompletu szkieletu.
- `coverage_diagnostics` występuje w finalnych próbach z MaskDetails lub
  RendererId. Rejestruje do 4096 zakresów z oznaczeniem limitu, rankiem,
  aktualną tożsamością PSO/DSV/RTV, stanami depth, blend, stencil i wynikiem
  replay. Dynamiczne wartości OM pochodzą z rzeczywistych wywołań COM,
  a brak obserwacji oznacza null. Reset, ClearState i ExecuteBundle kończą
  poprzedni dowód. Warianty blended podlegają asynchronicznej kwalifikacji
  diagnostycznej, bez dodawania ich pikseli do maski.
- MaskDetails uruchamia do 32 dowodów ditheringu na podstawie sześciu
  dokładnie audytowanych PS. Kopia rzeczywistych CBV b0/b7 używa markera
  klatki i drawu. Opcjonalny odczyt 64×64 t67 wymaga jawnego PSR+NPSR
  wszystkich potencjalnych warstw, żywego widoku, prywatnego SRV i osobnego
  markera. Rewizja oryginalnego deskryptora obowiązuje do readback.
  Stan źródła pozostaje zachowany. Budżet GPU kopii obejmuje do 4 MiB
  committed buffers i jedną stertę 64 KiB. Brak dowodu jest jawny.
  Przy jednoczesnym RendererId lub PostRendererId MaskDetails może zachować
  `pre_dlss/npc_renderer_id_raw.dds` jako R32G32_UINT (etykieta, bity głębi)
  sprzed resolve. Plik wchodzi do budżetu obrazów, limitu dysku i atomowej
  publikacji. Niedostępność lub brak budżetu są jawne w JSON.
- D32 transparent identyfikuje rzeczywiste aktywne RTUseBegin/End, żywy
  holder i resource. Cztery opcjonalne dowody odroczonego stanu mają osobne
  limity, bez zużywania obowiązkowych slotów. Zapisujemy także przyczyny
  nieprzydzielenia dowodu. Test hologramu obejmuje oryginalny PS, blend,
  depth, stencil i RGB. Kompozycję native/post uzależniamy nadal od
  rzeczywistego powiązania domen D32 i koloru, dowodu finalnego zasłonięcia
  oraz konfliktów właścicieli. Distortion pozostaje poza replay.
- Zebrane dowody A/B są z syntetycznych scenariuszy GPU z rzeczywistymi
  shaderami cache 2.5. Odbiór skuteczności i kosztu zmian wymaga nagrania
  użytkownika w grze.

#### Pokrycie materiałów, rejestr t67 i D32 0.36.26

- Host cvdc.65, mask API11, coverage API2 i JSON60. Sufiks coverage v2
  pozostawia poprzedni układ struktur v1. Diagnostyka wyróżnia
  DeferredDecals oraz Hair_Opaque z rzeczywistymi członkami zatwierdzonego
  grafu. Zapisuje stan, zakres instancji, pełnego właściciela drawu,
  wiązania SRV wraz z ich pochodzeniem i osobne przyczyny odmowy.
- Trwałe źródła i kopie SRV mają niezależną pojemność. Mapy żywych stert
  mają do 1 048 576 slotów CPU i 2 097 152 shader-visible, 16 B na slot.
  Liczba źródłowych widoków noise wynosi maksymalnie 4096, materialnych
  Texture2D/Texture2DArray 65536. Kopie współdzielą opis źródła z jego
  cyklem życia, zachowując indywidualne rewizje. Jawne limity i błędy są
  rozróżniane. Format t67 R16G16B16A16_UNORM jest dopuszczony do odczytu
  przez prywatny SRV po sprawdzeniu rzeczywistego wiązania, kopiowania,
  stanu, markera i fence. Weryfikacja post-fence wymaga niezmienionej
  rewizji. Nie odtwarzamy etykiet na podstawie wzoru szumu.
- Wszystkie PSO DepthPrepass bez PS, również historyczne, wymagają
  strukturalnej kwalifikacji VS, 0RT, rzeczywistego D32S8 GE/zapis ALL,
  niezależnego stencil ALWAYS i bezpieczeństwa podziału instancji.
  Wynik geometry-only ma osobny status analizy, ewentualnego prywatnego
  drawu i zgodności z końcowym DSV. Geometria bez dowodu materialnego nie
  jest włączana do sparse pool etykiet. Późniejsze replay materialne
  pozostają źródłem pokrycia. Dostępne diagnostyki bez MaskDetails mogą
  zgłosić kwalifikację bez zbędnego nagrywania prywatnego drawu.
- Blended material obejmuje klasy GBuffer metal_base, decal z oryginalnym
  bias 838, sparse emissive oraz odrębne klasy hair basecolor i hair solid.
  Inspekcja DXIL, efektywne write masks, PSO, stencil, clip, discard i
  odczyty t8/t10/t33/t74/t67 są odrębne od dowodu rzeczywistego wiązania
  i pokrycia. Nie aktywujemy replay potencjalnie zapisującego UAV.
- D32 transparent wymaga właściwego `debf0c27`, zaakceptowanego RTUseBegin
  tego samego audytowanego SetRenderTargetsMain, poprawnej wielokrotności,
  rzeczywistego callsite OM, natywnego texture ID, żywego DSV i rewizji,
  zgodnej generacji listy, holdera oraz zakresu w grafie. Inne aktywne
  tagi nie mogą samodzielnie blokować dowodu. Powiązanie koloru RTV0
  `3d7e6258` sprawdzane jest oddzielnie. Odmowy mają osobne kody.
- W finalnym capture z MaskDetails maksymalnie cztery próby materialne
  obejmują ROI do 64×64 (dwie dla decal/post GBuffer, jedna dla hair
  basecolor, jedna transparent). Rzeczywisty oryginalny draw musi być
  jednoznacznie przypisany jednemu NPC, liście, generacji i audytowanemu
  wywołaniu COM. Zmiana PSO/OM, rewizji, alias, wielokrotny lub zagnieżdżony
  draw blokują dowód. Kopie koloru przed i po zachowują dokładny stan
  RENDER_TARGET i OM; bitowe mapy zmiany RGBA i skończonych komponentów
  RGB half zachowują status, marker i fence. Limit committed buffers
  koloru wynosi 3 MiB. Ograniczony ROI jest dowodem lokalnego wkładu,
  nie określa pokrycia całej postaci.
- D32 transparent może mieć dodatkowy odczyt rzeczywistych bitów 64×64
  przed i po drawie. Wymaga żywego R32_TYPELESS/D32_FLOAT subresource,
  read-only DSV, jawnego DEPTH_READ i NPSR, prywatnego SRV oraz znanej
  możliwości przywrócenia PSO, heaps i wszystkich znanych graphics/compute
  root tables. Źródło pozostaje w stanie odczytu, bez bariery. Osobny
  budżet do 1 MiB i dwa markery chronią dokładną kopię. Brak jednego
  etapu pozostawia status i brak bitów. Porównanie D32 pre/post i native
  jest bitowe. Post porównuje istniejącą głębię przy tym samym mapowaniu
  nearest i `DepthAgrees`, wyłącznie dla zgodnej dodatniej głębi native.
  Zapisujemy także rozkład końcowych etykiet w zmienionych pikselach ROI.
- Kompozycja masek dla blended materiałów, włosów pośrednich, szkła i
  hologramu jest zależna od udowodnionej rzeczywistej widoczności,
  właściciela oraz późniejszych zapisów materiału/koloru. Dowód ROI,
  równość GPU A/B i bitowe porównanie depth są przesłankami walidacji,
  bez automatycznego wypełnienia etykiet. Odbiór w grze pozostaje otwarty.

#### Powiązanie SRV z rzeczywistą stertą 0.36.27

- Host cvdc.66, mask API12, coverage API2 i JSON61. Sufiks hosta udostępnia
  niezależne liczniki rejestru SRV bez zmiany rozmiarów starszych wierszy API.
- Przy odczycie t67 i t8/t10/t33/t74 wymagamy rzeczywistej shader-visible
  sterty z wiązania graphics root, adresu slotu w jej zakresie, natywnej
  tożsamości COM urządzenia listy oraz zgodnego właściciela sterty. Sam uchwyt
  CPU bez tożsamości i cyklu życia sterty nie potwierdza widoku.
- Jeśli brakuje rejestracji, możemy obserwować rzeczywistą stertę puli CPU
  lub pierścienia gry 2.5 w ramach synchronicznego, pomyślnie zakończonego
  `GpuApi::InitDevice`, po weryfikacji instrukcji i flagi gotowości,
  aktualnego urządzenia, typu, flag i pojemności. Sloty sprzed tej rejestracji
  pozostają nieznane, aż do obserwacji zapisu/kopii. Budżety i kontrola
  żywotności są zachowane. Zwykłe hooki mutacji nie odczytują surowych
  wskaźników z globalnej struktury silnika.
- Odczyt t67 nadal wymaga dowodu stanu zasobu, mapowania SRV, markerów i
  rewalidacji tej samej żywej sterty, rewizji widoku i źródła po fence.
  Inne tekstury dostarczają diagnostyki wiązań do późniejszych prób pokrycia.
- `coverage_diagnostics.srv_registry` zachowuje liczniki całej sesji przy
  readbacku. Wynik elementu coverage dotyczy konkretnego drawu. Liczniki sesji
  nie zastępują tego dowodu.

#### Konflikty SRV, VRAM i diagnostyka VRS 0.36.28

- Host cvdc.67, mask API13, coverage VRS API1, SRV registry API2 i JSON62.
  Stare prefiksy hosta, coverage API2 i camera API11 zachowujemy.
- Rejestruj odrębne żywe obiekty CBV/SRV/UAV także przy nakładaniu się
  zakresów numerycznych. Konflikt slotu wymaga zgodności stride i reszty
  uchwytu. Przy lookup z GPU korzystaj z rzeczywistego obiektu bound heap.
  Kopia CPU ma źródło ze sterty niewidocznej dla shadera. Nierozstrzygnięta
  mutacja wspólnego slotu unieważnia wyłącznie pasujące sloty. Weryfikuj
  prywatny marker cyklu życia oraz tożsamość rzeczywistego urządzenia.
- Kontekst zapisu można rozstrzygnąć przez potwierdzone callsites alokatora
  gry 2.5 dla CreateShaderResourceView i CopyDescriptors, pasywny unwind,
  aktualny ticket puli z InitDevice, dokładne rejestry i payload wywołania.
  Jeśli dowód jest niejednoznaczny, zachowujemy brak. Nie odtwarzamy
  niezaobserwowanych danych. Zachowujemy ograniczoną historię kopii CPU
  przy późnym odkryciu stert i odwołujemy niepewne dowody materialne oraz t67.
- Po zakończeniu poprzedniego przechwycenia (także preliminary i anulowaniu)
  nowe alokacje oczekują pasywnie na potwierdzone zwolnienie zasobów GPU
  przez retire/reap i zwolnienie oczekujących palet. Obowiązuje dotychczasowy
  timeout. Wynik eWarnOutOfVRAM (39) Streamline ma jawny status i odczyty
  budżetu; certyfikat DLSS nadal wymaga sukcesu Evaluate.
- Zachowaj 32 próby ditheringu z rezerwą dla depth i materiału oraz
  obserwowaną bazową stopę VRS, combinery i status obrazu shading rate
  na konkretnej generacji listy. Zapisuj niewiedzę po reset/clear/bundle
  oraz przy braku obserwacji. Samo ustawienie bazowej stopy nie potwierdza
  efektywnej stopy na danym pikselu.
- Testy GPU wykazały równoważność instrumentacji ID oraz rozbieżność
  pokrycia prepass/material przy różnej stopie VRS. Potwierdź rzeczywiste
  t67 oraz stany przy drawach w grze. Piksele prepass bez dowodu
  widocznego materiału zachowują niepewną etykietę.

#### Pominięci właściciele, odczyt t67 i obrazu VRS 0.36.29

- Klatki z widoczną postacią z audytowanych systemów animowanego tłumu
  q303 paradise i inst_club odrzucamy przed jakimkolwiek zapisem, jeżeli
  wybrano maski lub pozy NPC bądź ich diagnostykę. Dowód wymaga powiązania
  żywego komponentu ze źródłem animacji i właścicielem drawu, poprawnego
  markera, fence, grafu, tego samego D32 i bitowej równości dodatniej głębi
  natywnego piksela. Klasyfikacja ma jawny zakres katalogu 2.5. Gdy dowodu
  brakuje, status w JSON ujawnia brak możliwości oceny; kwalifikacja
  pozostałych nierozpoznanych ciał nadal należy do etapu offline.
- Dla filtra ID można obliczać wewnętrznie. Pliki ID i inne dane są
  zapisywane zgodnie z przełącznikami. Surowe tagi diagnostyczne bit31=1
  oznaczają właścicieli tła, bit30 wskazuje potwierdzoną klasę tłumu.
  Bity 0..29 to lokalny identyfikator rejestru; UINT32_MAX oznacza nadal
  nieznanego właściciela. Klasyczne API ID sprowadza tagi tła do zera.
- Odczyt t67 oraz obrazu VRS z bieżącego drawu wymaga potwierdzonego
  stanu całego widoku, albo audytowanego natywnego trackera zasobu i
  rozstrzygniętego łańcucha submission. Odczyt t67 zachowuje ponowną
  weryfikację deskryptora i jego pochodzenia. Obraz VRS jest R8_UINT,
  maksymalnie 32 próby po 65536 bajtów, dowiązane do konkretnego drawu,
  w tym tej samej generacji listy, markera i potwierdzonego fence.
  Rejestruj statusy nieudanych dowodów; efektywna stopa VRS i końcowa
  maska wymagają dodatkowego dowodu.
- Limit CPU obserwacji skinningu i osobno kopii kolektora wynosi 1 GiB.
  Limit GPU pozostaje 256 MiB. Zachowujemy kontrolę przepełnienia,
  anulowanie, cleanup, timeout i zasady retire.


#### Przygotowane ciała, odzyskiwanie pokrycia VRS i klasy shaderów 0.36.30

- Jeżeli wybrano dane NPC, zrzut jest odrzucany również przy dowodzie
  widoczności audytowanego przygotowanego ciała. Katalog 27 szablonów wymaga
  dokładnej tożsamości zasobu szablonu, załadowanej siatki, nazwy komponentu,
  CRUID komponentu i źródła, unikalnego entCorpseComponent root oraz wiązań.
  Tylko oryginalny draw takiego zarejestrowanego komponentu z dokładną,
  dodatnią głębią D32 na końcu sceny daje powód ExcludedBody. ExcludedCrowd
  zachowuje znaczenie instancjonowanego tłumu. Dane te mają wspólną bitową
  przestrzeń tagów owner raw API5, a typ i generacja należą do słownika.
  Pozostałe klasy ciał i dekoracje podlegają kwalifikacji offline.
- Klasy nowo dopuszczonych shaderów to GBuffer z dodatkowym kontrolowanym
  discard oraz Hair_Opaque 3RT z konserwatywnym SV_DepthLessEqual o wartości
  dokładnie rasterowej. Kwalifikacja wynika z inspekcji DXIL, stanu PSO,
  tożsamości DSV i węzła grafu. EQUAL/KEEP zachowuje oryginalną płaszczyznę
  stencil, referencję i maskę odczytu. ALWAYS/REPLACE nie warunkuje widoczności
  od stencil. Prywatny replay nie zapisuje stencil ani oryginalnych RT.
- Jeżeli wybrano maskę renderer ID, dopuszczony przebieg materiału GBuffer
  przy potencjalnie coarse VRS może być dodatkowo odtworzony z oryginalnymi
  VS/PS w 1×1 na prywatnym DSV. Zachowujemy i przywracamy dokładny original
  shading rate i jego combinery, bez zmieniania obrazu VRS. Sparse przechowuje
  niezależne najbliższe głębokości materiału i zwykłego replay dla każdego
  NPC/piksela. Resolve wystawia etykietę dowodu tylko przy dokładnej dodatniej
  głębi sceny, unikalnym właścicielu i tej samej dodatniej etykiecie zwykłego
  replay. Uzupełniamy jedynie surowe, wyczyszczone piksele ID z takim dowodem.
  Nie jest to dowód temporalnej rekonstrukcji ani faktycznego zapisu koloru
  w pierwotnym coarse draw. Obie maski ID wykorzystują wynik z zachowaniem
  dotychczasowych kontroli głębi po DLSS. Diagnostyka zapisuje liczniki,
  status i opcjonalnie pre_dlss/npc_id_material_proof.dds.
- Odczyt t67 może wykorzystać niezależny native first-use tracker, gdy bieżący
  wpis jest potwierdzenie nieobecny, dziennik listy nie dotyka zasobu, a
  resolver i łańcuch submission potwierdzają stan. Niejednoznaczny holder,
  wyłączenie trackera oraz stan wyłącznie globalny mają jawne powody odmowy.
- Minotaur (68 nazw kości) ma osobne rozpoznanie w diagnostyce odrzucenia pozy.
  Kontrola kompletności 66 wymaganych kości humanoidalnych pozostaje aktywna.
  Nie wolno uzupełniać braków z referencyjnej pozy ani z obcego rigu.
- Host cvdc.69, mask API15, JSON64. Odbiór w grze ma potwierdzić faktyczne
  odrzucenie widocznych przygotowanych ciał, odczyt t67, poprawność obu masek,
  działanie nowych klas i regresję szkieletów.

#### Przenoszone ciała, mechaniczni NPC i dowód materiału 0.36.31

- Zbieramy dane humanoidalnych NPC. Widoczny, potwierdzony dron lub mech
  powoduje pominięcie całego zrzutu. Typ jest odczytywany z rzeczywistej
  encji, a rozpoznane mechaniczne rigi stanowią dodatkowy dokładny dowód.
  Ocena widoczności opiera się na końcowych dodatnich pikselach maski.
  Rozpoznane niehumanoidalne typy nie wymagają obserwacji ich szkieletów.
  Tryb RGB-only wykonuje potrzebny wewnętrzny native depth/mask według
  zależności tej reguły, z zapisem wyłącznie zamówionych plików.
- Gdy gracz podnosi, przenosi, odkłada albo rzuca ciało, kolektor pomija
  zrzuty, pozostawiając aktywną serię. Stan PlayerStateMachine.BodyCarrying
  i obserwacja mounta są czytane pasywnie na wątku gry. Zmiana stanu podczas
  nieukończonego zrzutu powoduje anulowanie przed atomową publikacją.
  Niedostępny stan, scena przejściowa i widoczny mechaniczny NPC mają
  osobne statusy w logu. Po ustaniu warunku seria podejmuje następne terminy.
- Kwalifikacja Hair_Opaque obejmuje zweryfikowaną strukturę PS z czterema
  RT, SV_DepthLessEqual o wartości SV_Position.z, discard i stencil
  EQUAL/KEEP. Zachowujemy wcześniej zweryfikowaną klasę trzech RT.
  Przebiegi GBuffer bez discard mają oddzielną kwalifikację w zależności
  od inspekcji WaveActiveBitOr i oryginalnego PSO.
- Testy GPU wykazały nadmiar pokrycia prywatnego replay 1×1 przy innym
  oryginalnym VRS. API material recovery v2 zapisuje niezależny dowód
  materiału z zachowaną oryginalną stopą VRS w ramach zwykłego replay.
  Dokładny D32, wspólny właściciel, brak niejednoznaczności i czysty raw ID
  są nadal wymagane. W diagnostyce widnieje także liczba pikseli replay
  odpowiadających raw clear bez potwierdzonego dowodu materiałowego.
  Niepełność innych przebiegów uniemożliwia arbitralne odejmowanie etykiet.
- Dla t67 oprócz dowodu stanu zasobu dopuszczamy niezależny dowód pełnego
  uploadu rzeczywistej tekstury. Wymaga on dokładnego źródła, generacji,
  mapowania SRV, poprawnego fizycznego payloadu, markerów i fence właściwej
  kolejki oraz kontroli późniejszych modyfikacji. Odczytane 4096 słów float32
  zachowuje rzeczywistą warstwę i mapping. Oba rodzaje dowodów mają osobne
  statusy; utrata któregokolwiek wymagania odwołuje jego payload.
- API pustej obserwacji ID zachowuje rzeczywisty odczyt z GPU, marker,
  fence, graf i D32. Wymaga stabilnego, pełnego snapshotu rejestru oraz
  niezależnej maski replay bez widocznych i niejednoznacznych etykiet,
  bez pominiętych znanych NPC, potwierdzonej obserwacji właścicieli i grafu
  przezroczystości. Nieznana odmowa przy zarejestrowanych kandydatach NPC
  pozostaje powodem braku certyfikatu. Surowe clear, background i unknown mają
  osobne liczniki. Dostępny wynik oznacza obserwowaną maskę bez dodatnich
  NPC, zachowuje częściowe pokrycie i nie zmienia legacy dowodu DSV.
- Obserwacja skinningu humanoidalnych NPC uwzględnia dodatkowy margines
  frustum i kolejne próby w uzgodnionym budżecie czasu. Odrzucenie z powodu
  niepełnej pozy zachowuje szczegóły nieskutecznych prób GPU. Wymóg 66
  kości i kontrola źródła/skali/projekcji pozostają obowiązujące.
- Host cvdc.70, mask API16, JSON65. Odbiór w grze obejmuje filtry sceny,
  puste maski, włosy i zarost, t67, VRS, pozy w ruchu kamery oraz jednolite
  RGB w trakcie przejścia. Wybrana, dokładnie jednolita klatka RGB może
  zostać pominięta przez mod; ogólna jakość obrazów pozostaje oceną offline.

#### Kwalifikacja shaderów według struktury i pełny katalog 0.36.32

- Dla nieblendowanego GBuffer 3/4 RT i kryjących włosów zachowujemy
  oryginalny program, wszystkie discard, głębię i operacje stencil.
  Dodatkowe wyjście ID nie zastępuje wyjść materiałowych. Sam licznik lub
  położenie discard nie wyklucza zwykłych materiałów i klasy włosów.
- Hair_Opaque wymaga pełnej zadeklarowanej sygnatury wyjść koloru i dokładnego SV_Position.z w
  SV_DepthLessEqual. Zapis po rozgałęzieniu jest dopuszczalny z dowodem,
  że każdy osiągalny powrót przechodzi przez ten zapis. Dopuszczone stany
  stencil wynikają z rzeczywistego PSO. EQUAL/KEEP wymaga skopiowania
  oryginalnej płaszczyzny przy prywatnym replay. ALWAYS/REPLACE zachowuje
  oryginalne zapisy stencil podczas instrumentacji oryginalnego drawu.
- Obserwacja WaveActiveBitOr zachowuje instrukcję i wszystkie predykaty.
  Dla prywatnego replay rozumujemy niezależnie o zasięgu odrzucenia
  fragmentów, ponieważ split instancji może zmienić skład wave. Przebiegi
  o niepotwierdzonej niezależności mają możliwość instrumentacji oryginalnego
  drawu przy ścisłym stanie D32/stencil i nie otrzymują nowego dowodu
  replay. Utrzymujemy wcześniejszą, przebadaną klasę overlay 4RT w jej
  dokładnym kontrakcie PSO. Przebiegi z UAV, dodatkowymi wave lub nienatywną
  głębią wymagają osobnego dowodu.
- Katalog kwalifikacji wszystkich 13 017 niezerowych par VS/PS z cache 2.5
  zawiera wyniki inspekcji, składania i walidacji DXIL oraz ograniczenia
  poszczególnych ścieżek. Katalog służy audytowi, a decyzja w rozgrywce
  wymaga aktualnego bytecode, prawdziwego PSO, wiązań, właściciela, grafu
  i D32. Nie publikujemy bytecode gry. Maski pozostają niezależnymi
  obserwacjami, z natychmiastową kontrolą głębi i odwzorowaniem po DLSS.
- Host cvdc.71, mask API16, JSON65. W istniejącej masce flag diagnostyki
  przygotowania PSO wartości 128, 256 i 512 oznaczają odpowiednio dowód
  niezależności pokrycia wave, zgodność z wcześniejszą klasą overlay i
  dokładną głębię Hair_Opaque. Odbiór w grze sprawdza widoczne ubytki
  wszystkich tych klas w obu maskach oraz liczniki przygotowania PSO.

#### Niezależny dowód DepthPrepass i ponawianie pustej obserwacji 0.36.33

- Jeżeli kompletna obserwacja rejestru kandydatów stała się niestabilna
  przed odczytem pustego ID, kolektor może ponownie uzbroić przechwycenie.
  Wymagamy surowej obserwacji bez pozytywnych fragmentów, niezależnej
  dostępnej pustej maski i poprawnego owner callback. Brak stabilności
  pozostaje powodem odrzucenia po wyczerpaniu dotychczasowego budżetu
  dwóch prób końcowych lub limitu czasu. Nie osłabiamy warunku unknown,
  gdy istnieją kandydaci NPC. Log i JSON zapisują liczniki rejestracji
  i wyrejestrowań przy uzbrojeniu i odczycie oraz bit przyczyny retry 8.
- Diagnostyka VRS wymaga oddzielnej obserwacji oryginalnego DepthPrepass
  z niepustym PS i discard. Dodatkowy cel R32G32_UINT zawiera etykietę
  właściciela oraz bity surowej raster Z, zachowujemy oryginalny VS/PS,
  głębię, stencil, VRS i oryginalną kolejność GPU. Certyfikat programu
  wymaga audytowanej sygnatury i PSO oraz dokładnych powiązań przy draw.
  Rezultat może różnić się od GBuffer, gdy w prepass stosowany jest
  obraz VRS, a GBuffer używa 1×1 i innej próbki ditheringu.
- Dowód pomocniczy w osobnym buforze sparse zachowuje najbliższą głębię
  kwalifikowanego prepass dla każdego wpisu NPC/piksel. Resolve wymaga
  unikalności, bitowo równej dodatniej D32 sceny i zgodnej etykiety
  klasycznego replay. Łączymy go z surowym tagiem oryginalnego prepass
  i identycznym zasobem D32. Różne bity surowej raster Z i D32 pozostają
  jawne. Nie traktujemy tego dowodu jako zapisu koloru GBuffer.
- Przy **Mask and draw-owner details** i wybranej masce ID JSON66 zapisuje
  diagnostykę `depth_owner_observation` oraz, w dostępnym budżecie,
  `pre_dlss/npc_depth_owner_raw.dds` i `pre_dlss/npc_depth_owner_proof.dds`.
  Dowód dodatkowy jest liczony niezależnie od dotychczasowej maski ID
  i nie zmienia jej etykiet. Włączenie go do maski wymaga uzgodnienia
  definicji pokrycia. Oba obrazy podlegają kontroli markerów i atomowemu
  zapisowi oraz są pomijane, gdy zabraknie budżetu na diagnostykę.
- Host cvdc.72, mask API17 i JSON66. Wyniki sprzętowe i kompletność
  obserwacji rzeczywistych przebiegów wymagają oddzielnej weryfikacji
  podczas zwykłej rozgrywki.

#### Uzupełnianie ID potwierdzoną powierzchnią NPC 0.36.34

- Użytkownik dopuścił maskę ID obejmującą potwierdzone powierzchnie NPC
  niezależnie od zapisu materiału GBuffer. Mechanizm z 0.36.33 jest
  uruchamiany dla końcowego przechwycenia, gdy wybrano natywne lub post
  ID. Dodatkowe obrazy pozostają zależne od Mask and draw-owner details.
- Przy poprawnym oryginalnym ID i potwierdzonym zasobie D32 uzupełniamy
  tylko surowy sentinel clear. Wymagamy dodatniej etykiety oryginalnego
  DepthPrepass z niepustym PS discard, dokładnego niezależnego dowodu
  bitowej równości dodatniej głębi sceny oraz jednoznacznego klasycznego
  replay. Wszystkie trzy etykiety muszą wskazywać tego samego NPC.
  Oryginalna raster Z może różnić się od fine-pixel D32, ale musi być
  dodatnia i prawidłowa. Tło, unknown i dodatnie oryginalne tagi
  zachowują dotychczasowe zachowanie. Nie przyjmujemy zastępczej maski,
  jeśli oryginalny wynik ID jest niedostępny. Pokrycie materiałowe ma
  pierwszeństwo i jest raportowane osobno.
- Uzupełnione piksele natywne są przenoszone po DLSS w istniejącej
  konwencji nearest source i z kontrolą zgodności zapisanej głębi.
  Odrzucony piksel otrzymuje unknown. JSON67 zapisuje liczniki uzupełnień
  natywnych oraz zaakceptowanych i odrzuconych przeniesień po DLSS,
  zbiorczo i dla NPC. Nie jest to dowód temporalnej rekonstrukcji RGB.
- W przypadku niedostępnego dowodu, limitu lub braku gotowego PSO
  zachowujemy dotychczasową maskę i jawne przyczyny. Nowy dowód nie
  zmienia certyfikatu pustej maski, filtrów datasetu ani niezależnego
  replay. Użycie dowodu należy do obliczeń wybranej maski ID, zapis
  diagnostyczny ma niższy priorytet. Zasoby pozostają rozliczone w
  dotychczasowych limitach i są sprzątane po anulowaniu.
- Host cvdc.73, mask API18, JSON67. Tryb prewarm z osobnym bitem 4
  przygotowuje warianty DepthPrepass z zaobserwowanych PSO podczas
  rozgrywki wyłącznie przy wybranym ID. Zachowuje osobne limity i
  priorytet dotychczasowej kolejki. Nie wprowadza dodatkowego renderowania.

#### Kompozycja materiałów przezroczystych 0.36.35

- Kompozycja obejmuje obie metody maskowania NPC w rozdzielczości native
  i po DLSS. Dla RGB/depth-only nie uruchamiamy dodatkowych przebiegów.
  Dowód z finalnego zrzutu jest używany także przy wyłączonej diagnostyce.
- Dopuszczenie shaderów wynika ze struktury rzeczywistego DXIL i PSO.
  Obsługiwane są szkła dual-source oraz materiał z `ONE/INV_SRC_ALPHA`
  albo `ONE/SRC_ALPHA`, D32 read-only, GEQUAL i trzy rzeczywiste sloty
  RTV z celowo pustym RTV1. Zachowuj oryginalny VS/PS, całe drawy,
  odrzucenia fragmentów i rasteryzację. Późniejsze discard zależne od wave,
  UAV, forced early depth oraz niezbadane stany nie otrzymują dowodu.
- Widoczna geometria potwierdzonego szkła należy do NPC także przy zerowej
  zmianie RGB. Pozostałe klasy wymagają faktycznej skończonej zmiany RGB,
  w tym efektu o zerowym alpha, i zgodności z końcowym RGB native. Nie
  odtwarzamy distortion z zapisami UAV. Prywatny przebieg D32S8 zachowuje
  oryginalny program, przygotowany z zero-RT po kwalifikacji. Źródłowy
  D32 jest odczytywany w obserwowanym stanie DEPTH_READ | NPSR, bez bariery.
- Źródłowe RTV0 i D32 wymagają rzeczywistego holdera, potwierdzonej
  tożsamości zasobu, rewizji, audytowanego OM i powiązania grafu. Kopie
  deskryptorów, także pustego RTV1, powstają w chwili oryginalnego bindu.
  Kopiujemy RGB przed i po drawie, przywracając dokładny stan RTV0.
  Marker, fence po klatce, dokładna generacja batchu i właściciel
  komponentu potwierdzają próbę. Nie używamy samej równości RGB do
  wykluczenia późniejszego zapisu. Oddzielny rejestr grafu przechowuje
  możliwe późniejsze zapisy koloru i UAV oraz unieważnia obszar dowodu
  przy niezweryfikowanym zapisie. Udowodnione nośniki RTV z obserwowaną
  scissor mogą blokować tylko ograniczony prostokąt. Scissor nie jest
  dowodem pokrycia postaci. Nieznany zapis bez ograniczenia blokuje cały
  dowód. Zachowujemy pierwotne porównania maski opaque i ID.
- Piksel zakwalifikowanego przezroczystego materiału może zastąpić
  etykietę tła albo zasłoniętego NPC. Wymagamy dodatniej głębi fragmentu,
  bitowej zgodności dodatniej obserwowanej D32 z native oraz testu GE.
  Nie przenosimy głębi transparent do zapisywanego obrazu depth.
  Różni potwierdzeni przezroczyści właściciele w tym samym pikselu tworzą
  niepewność również w razie braku prawa do promocji któregoś z nich.
  Klasyczna maska zachowuje zero dla niepewności na granicy eksportu.
  Post DLSS korzysta z istniejącego point-load i kontroli głębi obu domen.
- Budżet modułu wynosi do 20 prób i 1 GiB łącznych committed allocations
  GPU/readback. Przy większej rozdzielczości pojemność może być mniejsza.
  Wszystkie bufory dowodowe są sprzątane przez retire. Odczyt i kopie
  wewnętrzne podlegają dotychczasowym limitom kolektora, a brak dodatkowej
  pamięci nie usuwa prawidłowej maski opaque. JSON68 raportuje liczniki
  slotów, właścicieli, odmów, konfliktów, pikseli i przeniesień post.
  Nie zmieniamy wymagania atomowej publikacji i filtrów sceny.
- Host cvdc.74, mask API19, transparent mask API1. Testy GPU sprawdzają
  rzeczywiste programy z cache 2.5 oraz pełny odczyt bitów dowodu. Rzeczywista
  dostępność D32, dowodów późniejszych zapisów i wielkość pokrycia w grze
  pozostają do potwierdzenia po wgraniu paczki.

#### Kwalifikacja stanów i dodatkowe wyjście transparent 0.36.36

- Dla RTV0 i D32 pierwszeństwo ma dokładny lokalny stan COM. Znany
  konflikt, niepełna historia lub alias blokują próbę. Przy rzeczywistym
  braku wpisu używamy osobnego certyfikatu natywnego trackera jednego
  subresource, ze stabilną tożsamością holdera, potwierdzonymi pierwszym
  i bieżącym stanem, tym samym nagraniem oraz faktycznym submission.
  D32 pozostaje w DEPTH_READ|NPSR z opcjonalnym PSR, RTV0 wymaga dokładnego
  RENDER_TARGET. Po draw sprawdzamy tożsamość obu zasobów i pierwotny
  certyfikat. Późniejszy odczyt GPU wymaga pełnego dowodu submission oraz
  markerów i fence. Brak dowodu jakiegokolwiek późniejszego slotu utrzymuje
  go jako potencjalny zapis obszaru.
- Non-dual-source premultiplied i source-alpha mogą mieć wyjście Target0
  albo Target0+Target2, przy pełnej inspekcji DXIL i oryginalnego PSO.
  Zachowujemy wszystkie warunki discard i oryginalny RTV2 gry. Draw
  zapisujący wyłącznie RTV2 nie wnosi etykiety; potwierdzony zerowy
  write mask RTV0 pozwala wykluczyć ten konkretny cel, przy zachowaniu
  kontroli potencjalnych zapisów UAV.
- Dołączenie dowodu właściciela działa niezależnie od przełącznika
  diagnostyki. Liczniki rozliczają każdą próbę raz, a JSON69 zapisuje
  odrębne przyczyny kwalifikacji, dowody stanów z chwili drawu i finalny
  status slotu. Przy `Mask and draw-owner details` zapisane są pełne wiersze
  prób i, gdy wystąpiła kompozycja, opcjonalny obraz
  `pre_dlss/npc_transparent_composition.dds` (R32G32B32A32_UINT). Zawiera
  kandydata, potwierdzonego uczestnika, pierwotną etykietę replay i ID.
  Ostatnie dwa pola dotyczą pikseli z rozstrzygniętą kompozycją lub
  konfliktem. UINT32_MAX kandydata oznacza konflikt, a ID sprzed
  kompozycji jest jawnie niedostępne, gdy brakowało bazowej maski ID.
  Kopia podlega budżetom i atomowemu zapisowi z pozostałymi plikami.
  Obrazy surowe pełnych slotów nie są eksportowane przez tę opcję.
- Host cvdc.75 zachowuje mask API19 i dodaje sufiks API20. Nadal obowiązują
  limit 20 slotów, 1 GiB GPU/readback i dotychczasowa kontrola głębi podczas
  przenoszenia obu masek po DLSS. Weryfikacji dostępności dowodu w grze oraz
  niezależnej oceny kompletności masek nie zastępuje test GPU poza grą.

#### Zakres OM transparent i odczyt głębi Streamline 0.36.37

- `Transparents` wyznacza osobno unikalny setter OM i odpowiadające mu
  ciągłe węzły `RenderElements` zakończone jednoznacznym
  `EndRenderTargetsMain`, w tej samej grupie i randze submission przed
  native copy. W chwili bindu utrwalaj trzy rzeczywiste RTV i DSV.
  Draw musi należeć do tego samego zakresu settera, klatki, listy,
  generacji i żywego holdera. Reset, rebind, utrata żywego powiązania,
  niejednoznaczny setter lub delimiter blokują użycie wcześniejszej kopii.
- Przy braku znanego stanu compute-read tuż przed `OnlyValidNow` SetTag
  host może wykonać odczyt obok rzeczywistej kopii pełnej tekstury
  przez Streamline 2.14.1. Wymagaj audytowanych callsites EXE i sl.common,
  identycznego zasobu ze znanym flow, tej samej listy, generacji,
  pełnego R32 subresource oraz jawnego obserwowanego stanu COPY_SOURCE.
  Odczyt do prywatnego bufora nie zmienia stanu ani wiązań tekstury gry.
  Zachowuj markery klatki, generacji, kind, fence, akceptację tagu,
  tożsamość Evaluate oraz wszystkie porównania obrazu i producenta.
  Brak kopii, duplikat, konflikt, alias lub nieznany stan mają jawny status.
- Camera API12 dodaje pola diagnostyki próby kopii Streamline na końcu
  `rg_camera_depth`; stare prefiksy oraz mask API20 pozostają zgodne.
  JSON70 odróżnia kopię wykonaną przy oryginalnym CopyResource (timing=3)
  oraz dotychczasowy odczyt shaderem. Odczyt rzeczywistego tagu sam nie
  potwierdza pełnego łańcucha ModifyDepth, jeśli wyniki producenta i tagu
  różnią się bitowo. Nadal obowiązują wcześniejsze ograniczenia semantyki
  masek po DLSS i kwalifikacji datasetu offline.
