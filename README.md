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