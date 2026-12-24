# Stan projektu

**Wersja do odbioru** — 0.36.37, Cyberpunk 2077 2.5 na Windows x64, REDGraph cvdc.76, schemat `capture.json` 70. Kompilacja Release i testy GPU poza grą przeszły. Ostatnie zweryfikowane nagranie w grze pochodzi z 0.36.36.

## Gotowość funkcji

| Obszar | Stan |
| --- | --- |
| Obsługa kolektora | Wdrożone menu, konfigurowalny zapis, zrzut F8, seria F10, anulowanie F11, limit miejsca i atomowa publikacja. Użytkownik przetestował przełączniki oraz wykonał dłuższe nagrania. |
| RGB i głębia sceny | W 144 zrzutach z 0.36.36 sprawdzono kompletność i synchronizację obu par RGB i głębi. Zapisana głębia po DLSS jest przestrzennym odwzorowaniem głębi natywnej. |
| Maski NPC i identyfikatory | Obie metody zapisują maski natywnie i po DLSS. W 0.36.36 miały wspólne ubytki okularów i hologramów. Poprawka `frozen_om` w 0.36.37 przeszła testy GPU, a jej odbiór w grze pozostaje otwarty. |
| Rzeczywiste wejście głębi DLSS | Audyt `ModifyDepth` działał w 0.36.36. W 0.36.37 dodano odczyt przy oryginalnej kopii Streamline i potwierdzono go bitowo na RTX 4070 Ti i WARP. Zapis w grze i powiązanie z `Evaluate` czekają na odbiór. |
| Kamera i animacja NPC | W 0.36.36 zweryfikowano parametry kamery we wszystkich 144 klatkach. Zaakceptowane szkielety miały komplet 66 wymaganych stawów. Projekcję 2D na obraz po DLSS odtworzono z zapisanych macierzy bez różnic. Współrzędne 3D są zapisane w układzie świata gry. |
| Kwalifikacja datasetu offline | Uzgodniona, odłożona do zakończenia odbioru moda. Aplikacja Python ma oceniać spójność i kompletność próbek, zachowywać źródła i eksportować zaakceptowane klatki. |

## Kolejne kroki

1. **Odebrać 0.36.37 w grze.** Nagrać zbliżenia okularów i hologramu na tle oraz ujęcia postaci częściowo zasłoniętych przez pojazdy. Włączyć obie maski replay, obie `Experimental renderer ID` i `Mask and draw-owner details`. Potwierdzić zapis i akceptację prób przezroczystości oraz sprawdzić ich piksele na RGB w obu rozdzielczościach.
2. **Potwierdzić rzeczywiste wejście DLSS.** Włączyć `DLSS input depth`, `ModifyDepth audit`, `Depth operations journal` i `Raw renderer camera data`. Sprawdzić `pre_dlss/dlss_input_depth.dds`, akceptację tagu, powiązanie z `Evaluate` oraz pełne porównanie bitowe z producentem. Ścieżka kopiowania Streamline w JSON ma `snapshot_timing=3` i `tag_copy_status=recorded`. Różnice względem producenta wymagają diagnozy przed potwierdzeniem tego łańcucha.
3. **Zamknąć walidację kolektora.** Powtórzyć dłuższą sesję z RGB, głębią, obiema metodami maskowania, szkieletami 2D i 3D oraz diagnostyką kamery i skinningu. Zestawić kompletność, synchronizację i przyczyny odrzuceń. Opisać potwierdzony zakres danych do artykułu osobno dla każdej modalności.
4. **Uzgodnić i wdrożyć kwalifikację offline.** Porównać maski z niezależną segmentacją RGB na ręcznie sprawdzonych klatkach, ustalić progi oraz zasady oceny niejednoznacznych postaci. Odrzucać z eksportu całe próbki bez wymaganych poprawnych anotacji i zapisywać powód. Zatwierdzić mapowanie stawów i sposób eksportu przed przygotowaniem datasetu.

Zgodność obu masek mierzy zgodność obserwowanego pokrycia. Pełne twierdzenie o *ground truth* wymaga oceny ich wspólnych ubytków. Etykiety po DLSS opisują geometrię klatki natywnej na siatce wyjściowej, z ograniczeniami wynikającymi z temporalnej rekonstrukcji RGB.

Aktualizuj ten plik po wydaniu i po odbiorze. Szczegółowe raporty, logi oraz materiały z eksperymentów zapisujemy lokalnie w `reports/`. Kontrakty techniczne opisują [specyfikacja moda](docs/mod-specification.md) i [integracja REDGraph](docs/redgraph-integration.md).
