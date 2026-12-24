# Cyberpunk Vision Data Collector

Projekt badawczy pozyskiwania i walidacji danych wizyjnych z Cyberpunk 2077 2.5.

Mod zapisuje wybrane obrazy RGB, głębię i maski NPC w rozdzielczości natywnej
lub po DLSS oraz dostępne adnotacje bieżącej pozy animowanej NPC.
Maska zachowuje oryginalne wycinanie pikseli i głębię zweryfikowanych shaderów.
Pominięcia zapisuje JSON. Przezroczyste materiały są komponowane na podstawie
odrębnego dowodu geometrii, właściciela, głębi i końcowego koloru.

## Stan projektu

Aktualna gotowość funkcji, wyniki odbioru i kolejne kroki są w [STATUS.md](STATUS.md).
Szczegółowy kontrakt opisują [specyfikacja moda](docs/mod-specification.md)
i [dokumentacja integracji REDGraph](docs/redgraph-integration.md).

## Licencja

Kod kolektora jest udostępniany na warunkach
[PolyForm Noncommercial License 1.0.0](LICENSE). REDGraph i RED4ext.SDK
zachowują własne licencje MIT.

## Cytowanie

Jeśli publikujesz zbiór danych zebrany przy użyciu kolektora lub wyniki oparte
na takim zbiorze, zacytuj **Cyberpunk Vision Data Collector** i podaj wersję
użytą do przechwycenia danych. Dane do cytowania są w [CITATION.cff](CITATION.cff)
i w opcji **Cite this repository** na GitHubie.
