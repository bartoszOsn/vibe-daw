# Vibe DAW — wymagania produktowe (PRD)

Właściciel: Bartek (Product Manager). Agenci nie edytują tego pliku; propozycje zmian trafiają do
sekcji „Questions for PM” w `docs/PROGRESS.md`.

Wersja: 1.8 (2026-12-25): wibrato i płynne przejścia w syntezatorze oraz limiter i nasycenie w fazie 2,5 (12.10, 12.11)

## 1. Wizja

Vibe DAW to cyfrowa stacja robocza audio (DAW) wzorowana na Abletonie, w pełni używalna bez AI,
ale zaprojektowana tak, żeby agent AI mógł zrobić w niej wszystko, co człowiek. Agent tworzy muzykę
**atomowo**: ścieżki, instrumenty, klipy MIDI, efekty, automatykę. Nie jest to czarna skrzynka
generująca gotowy plik audio (w stylu Suno).

Użytkownik podłącza własną subskrypcję AI (np. Claude) przez rozbudowany serwer MCP.

## 2. Użytkownicy

1. **Główny cel:** osoba z częścią umiejętności, która potrzebuje AI do uzupełnienia luk
   (np. aranżuje, ale nie umie miksować, albo miksuje, ale potrzebuje pomocy z kompozycją).
2. Doświadczony producent szukający „drugiego ucha” i inspiracji.
3. Osoba bez umiejętności: AI buduje utwór od zera, ale nadal atomowo i edytowalnie.

## 3. Rola agenta AI

- Zakres autonomii zależy od użytkownika: od pełnej edycji projektu do trybu „tylko odpowiadam na pytania”.
- Agent ma dostęp do wszystkiego, do czego ma dostęp człowiek.
- **„Uszy” agenta (priorytet):** analiza dźwięku dla pojedynczej ścieżki, wybranych ścieżek i całego miksu:
  opisy tekstowe, spektrogramy, statystyki (głośność, szczyty, pasma). Agent może „przesłuchać” wtyczkę lub preset.
- DAW musi być w pełni używalny bez AI.

## 4. Zakres MVP

| # | Funkcja | Opis |
|---|---|---|
| 1 | Arrangement View | Ścieżki MIDI i audio, klipy, piano roll, automatyka, transport. Bez Session View. |
| 2 | Nagrywanie | Audio z mikrofonu, MIDI z klawiatury. |
| 3 | Wtyczki | Hosting zewnętrznych VST3 (must have) oraz kilka podstawowych wbudowanych instrumentów i efektów. |
| 4 | Mikser | Głośność, panorama, sendy, ścieżki powrotne, master. |
| 5 | MCP | Pełny odczyt i zapis projektu oraz analiza audio („uszy”). |
| 6 | Wersjonowanie | Wersje projektu i porównanie A/B, dostępne także w UI dla zwykłego użytkownika. |
| 7 | Eksport | WAV i MP3. |

## 5. Poza MVP (później, poza fazami 2, 2,5, 3 i 4)

- Import i eksport projektów Abletona (mocne nice to have).
- Kreator „połącz z AI”.
- Czat z AI wbudowany w DAW.
- Obsługa ChatGPT (wymaga zdalnego serwera MCP).
- Generowanie audio modelem text-to-audio.
- Uruchamianie wtyczek w osobnym procesie (izolacja awarii).
- Katalog brzmień: indeks wtyczek i presetów użytkownika z automatycznymi opisami, dostępny dla agenta i człowieka (pomysł do rozważenia).
- Przypisywanie dowolnych przycisków i pokręteł klawiatury MIDI do funkcji i parametrów.
- Makra w grupach wtyczek (12.5): wspólne pokrętła, z których każde steruje kilkoma parametrami różnych wtyczek naraz. Po fazach 3 i 4.

## 6. Platformy

- Windows: platforma główna, testowana ręcznie przez PM.
- macOS: platforma poboczna, budowana i testowana automatycznie w CI.

## 7. Model biznesowy i licencja

- Produkt darmowy. Monetyzacja rozważana później, jeśli projekt się rozwinie.
- Kod open source na licencji GPLv3.

## 8. Wymagania niefunkcjonalne (założenia do potwierdzenia przez PM)

- Stabilne odtwarzanie bez trzasków przy typowym projekcie (16 ścieżek, kilka wtyczek) na przeciętnym laptopie.
- Projekt zapisuje się automatycznie i nie traci pracy po awarii wtyczki.
- Każda operacja dostępna w UI jest dostępna przez MCP.
- Interfejs i obsługa możliwie bliskie Abletonowi.

## 9. Faza 2: cały utwór bez wracania do Abletona

Cel: w Vibe DAW da się zrobić cały utwór, a AI pomaga w tym, czego użytkownik nie umie. Faza jest
realizowana ciągiem, z jednym testem PM na końcu. Każda funkcja działa w UI i przez MCP, a zmiany
w projekcie można cofnąć.

### 9.1. Edycja klipów

- **Łączenie (Ctrl+J).** Zaznaczone klipy na jednej ścieżce (MIDI lub audio) stają się jednym klipem, a przerwy między nimi ciszą.
- **Zapętlanie.** Klip MIDI lub audio można włączyć w tryb pętli. Rozciąganie prawej krawędzi powtarza wtedy zawartość dowolnie długo. Miejsca powtórzeń są widoczne na klipie. Zmiana nut w pętli zmienia wszystkie powtórzenia.
- **Kopiowanie przeciąganiem.** Przeciągnięcie klipu z wciśniętym Ctrl tworzy kopię zamiast przesuwać oryginał, w obrębie tej samej ścieżki lub na inną. Działa też dla kilku zaznaczonych klipów naraz, także z różnych ścieżek.
- **Dzielenie (Ctrl+E).** Istnieje w MVP. Musi działać także na klipach zapętlonych.

### 9.2. Nagrywanie bez luk

- Nagranie pozostaje ciągłe także wtedy, gdy komputer chwilowo nie nadąża (T-115).

### 9.3. Grupy ścieżek i sidechain

- **Grupy.** Kilka ścieżek można połączyć w grupę ze wspólną głośnością, panoramą, wyciszeniem i efektami oraz zwinąć ją w widoku.
- **Sidechain.** Wbudowany kompresor może reagować na sygnał innej ścieżki. Wtyczki VST3 z wejściem sidechain też mogą z tego korzystać.

### 9.4. Warp i wysokość dźwięku

- Klip audio dopasowuje się do tempa projektu bez zmiany wysokości.
- Wysokość całego klipu można zmienić bez zmiany długości.
- Punkty warp pozwalają ręcznie wyrównać rytm nagrania.

### 9.5. Przeglądarka sampli

- Użytkownik dodaje własne foldery z samplami, przeszukuje je po nazwie, odsłuchuje sample i przeciąga je na ścieżkę.
- Agent może przeglądać te same foldery oraz odsłuchać i przeanalizować sampel przed dodaniem go do projektu.

### 9.6. Lepsze „uszy” agenta

- Wykrywanie ścieżek, które się nawzajem zagłuszają, ze wskazaniem pasma i fragmentu utworu.
- Porównanie miksu z utworem referencyjnym wskazanym przez użytkownika: głośność, dynamika, pasma, szerokość stereo.

### 9.7. Edytor samplera

- Wbudowany sampler ma własny widok, w którym użytkownik dodaje, podmienia i usuwa sample, także przeciągając pliki z przeglądarki sampli lub z systemu.
- Dla każdego sampla ustawia się na klawiaturze zakres klawiszy i nutę bazową, a dźwięk można od razu odsłuchać.
- Zestaw perkusyjny da się ułożyć prosto: jeden sampel na jeden klawisz.

### 9.8. Kontrolki parametrów dopasowane do ich rodzaju

Dotyczy wbudowanych urządzeń, a we wtyczkach VST3 tych parametrów, o których wtyczka podaje potrzebne informacje.

- **Lista wyboru** dla parametrów z kilkoma opcjami, na przykład low-pass i high-pass w filtrze.
- **Przełącznik** dla parametrów włącz/wyłącz.
- **Wybór częstotliwości z klawiatury.** Przy częstotliwości otwiera się małe okno z klawiaturą. Wybór A4 ustawia 440 Hz. Nazwa nuty nie jest zapamiętywana, widać tylko herce.
- **Delay zsynchronizowany z tempem.** Wbudowany delay ma przełącznik: czas w milisekundach albo wartość rytmiczna (na przykład 1/8 lub 1/4, także z kropką i triolowa). Wartość rytmiczna jest zapamiętywana, więc po zmianie BPM czas delaya zmienia się sam.
- **Wpisanie wartości** po kliknięciu liczby, **powrót do wartości domyślnej** po dwukrotnym kliknięciu kontrolki i **dokładniejsza regulacja** z klawiszem Shift.

### 9.9. Wygodniejszy piano roll

- Gdy kursor jest nad obszarem nut, klawisz na tej samej wysokości podświetla się i pokazuje nazwę, na przykład C4.
- Kliknięcie klawisza gra tę nutę instrumentem bieżącej ścieżki, dopóki przycisk myszy jest wciśnięty.
- Nuta gra też krótko przy rysowaniu i przesuwaniu w górę lub w dół. Tę opcję można wyłączyć ikoną słuchawek.
- Podwójne kliknięcie w pustym miejscu dodaje nutę, a na nucie ją usuwa, bez włączania trybu rysowania.
- W trybie rysowania przeciągnięcie od razu ustala długość nuty. Kolejne nuty dostają długość ostatnio użytej.
- Siatkę wybiera się z listy, od 1/1 do 1/32, także triolową. Może też dopasowywać się do powiększenia, tak jak w MVP.
- Przytrzymanie Alt wyłącza przyciąganie do siatki.
- Nutę można skracać i wydłużać także od lewej strony.
- Działa kopiowanie, wycinanie i wklejanie (Ctrl+C, X, V), duplikowanie (Ctrl+D) oraz przeciąganie kopii z klawiszem Ctrl.
- Po wybraniu skali, na przykład a-moll, jej dźwięki są podświetlone. Można też ukryć pozostałe wiersze.
- W tle widać przygaszone nuty z innych ścieżek. Można wybrać, z których, albo je wyłączyć (wzór: FL Studio).
- Stempel akordów wstawia cały akord jednym kliknięciem. Typ akordu wybiera się z listy, a przy ustawionej tonacji podpowiadane są akordy do niej pasujące.
- Narzędzie cięcia dzieli nutę lub kilka nut jednym pociągnięciem.
- **Humanize.** Obok Quantize jest polecenie, które sprawia, że zaznaczone nuty (lub cały klip) brzmią jak zagrane przez człowieka:
  - Odchylenia czasu są ze sobą powiązane, jak u muzyka, który przez chwilę lekko się spóźnia, a potem wraca do rytmu. Nie są to niezależne losowe przesunięcia.
  - Siła uderzenia zależy od miejsca w takcie: mocne części taktu są akcentowane, a szybkie powtórzenia nierówne.
  - Dźwięki akordu nie zaczynają się idealnie razem, a długości nut lekko się różnią.
  - Użytkownik ustawia siłę efektu i osobno wpływ na czas, głośność i długość. Wybiera charakter: perkusja, klawisze, bas lub ogólny.
  - Efekt można odsłuchać przed zatwierdzeniem i wylosować inny wariant. Wynik zapisuje się w nutach, więc brzmi za każdym razem tak samo.

### 9.10. Graficzne panele wbudowanych instrumentów i efektów

Każde wbudowane urządzenie ma własny panel w stylu Abletona. Wykresy są interaktywne: przeciągnięcie punktu
zmienia parametr, a podczas grania widać, co urządzenie robi z dźwiękiem. Wartości liczbowe pozostają dostępne
obok grafiki.

| Urządzenie | Co pokazuje panel |
|---|---|
| Equalizer | Krzywa z punktami do przeciągania, a za nią widmo dźwięku na żywo. Na tym samym wykresie widać widmo innej wybranej ścieżki i zaznaczone miejsca, w których obie się zagłuszają (wzór: FabFilter Pro-Q) |
| Filtr | Krzywa filtra z punktem częstotliwości i rezonansu, widmo na żywo |
| Kompresor | Krzywa kompresji z progiem do przeciągania i wykres ściszania na żywo |
| Delay | Kolejne powtórzenia na osi czasu, z siatką rytmiczną przy synchronizacji z tempem |
| Reverb | Kształt wybrzmiewania zależny od wielkości i tłumienia |
| Chorus | Fala modulacji pokazująca szybkość i głębokość |
| Synth | Kształty fal oscylatorów, obwiednie z punktami do przeciągania, krzywa filtra |
| Sampler | Fala sampla i klawiatura z zakresami klawiszy (9.7) |
| Syntezator perkusyjny | Pady i kształt dźwięku wybranego bębna (9.11) |

### 9.11. Syntezator perkusyjny (eksperyment)

Trzeci wbudowany instrument, który tworzy bębny syntezą, bez sampli. Po wypróbowaniu PM decyduje, czy zostaje.

- Osiem padów: stopa, werbel, klaskanie, hi-hat zamknięty i otwarty, dwa tomy, talerz. Zamknięty hi-hat ucina otwarty.
- Każdy bęben ma kilka parametrów dopasowanych do siebie, na przykład stopa: wysokość, opadanie tonu, długość, atak i przester.
- Każdy bęben ma własną głośność i panoramę.
- Pady grają z klawiszy zgodnych ze standardem General MIDI.
- Kilka gotowych zestawów na start.
- Agent może ustawić każdy parametr i odsłuchać efekt.

### 9.12. Praca na wielu ścieżkach naraz

- Kilka ścieżek można zaznaczyć jednocześnie: Ctrl dodaje lub odejmuje jedną, Shift zaznacza zakres.
- Zmiana głośności lub panoramy jednej zaznaczonej ścieżki przesuwa pozostałe o tyle samo, więc proporcje między nimi zostają. Wyciszenie, solo i uzbrojenie do nagrywania działają na wszystkie zaznaczone.
- Zmiana kolejności, usuwanie, duplikowanie i grupowanie działają na wszystkie zaznaczone ścieżki.
- Każda taka operacja to jeden krok cofania.

### 9.13. Menu pod prawym przyciskiem myszy

- Menu przeglądarki (np. „Inspect”) i DevTools są niedostępne w aplikacji desktopowej.
- Własne menu pojawia się tam, gdzie są działania do wykonania. Przy działaniach widać skróty klawiszowe, a menu działa na całe zaznaczenie. Pola tekstowe mają menu z wycinaniem, kopiowaniem i wklejaniem.

| Miejsce | Przykładowe działania |
|---|---|
| Ścieżka | Zmień nazwę, duplikuj, usuń, zmień kolor, grupuj, wstaw ścieżkę audio lub MIDI |
| Klip | Wytnij, kopiuj, duplikuj, usuń, podziel, połącz, zapętl, zmień nazwę i kolor, wycisz; dla audio także warp |
| Puste miejsce na osi czasu | Wklej, wstaw klip MIDI, importuj audio |
| Nuty w piano rollu | Wytnij, kopiuj, wklej, duplikuj, usuń, kwantyzuj, humanizuj, wycisz |
| Urządzenie | Włącz lub wyłącz, duplikuj, usuń, presety, otwórz okno wtyczki |
| Parametr i suwak miksera | Przywróć wartość domyślną, wpisz wartość, pokaż automatykę |
| Automatyka | Usuń punkt, wpisz wartość, wyczyść automatykę |
| Sampel w przeglądarce | Odsłuchaj, dodaj do projektu, wczytaj do samplera, pokaż w folderze |

### 9.14. Sekcje utworu

- Nad osią czasu jest pasek z nazwanymi, kolorowymi sekcjami, na przykład zwrotka i refren.
- Całą sekcję można przeciągnąć, skopiować, powtórzyć lub usunąć razem z klipami i automatyką na wszystkich ścieżkach. Pozostałe sekcje się przesuwają.
- Kliknięcie sekcji przenosi do niej odtwarzanie, a sekcję można zapętlić.
- Agent zna sekcje i może na nich działać, na przykład na prośbę „wycisz bas w drugim refrenie”.

### 9.15. Tonacja i akordy utworu

- Projekt pamięta tonację (na przykład a-moll). Może się ona zmieniać w trakcie utworu.
- Pod sekcjami jest pasek akordów, który pokazuje, jaki akord obowiązuje w którym miejscu.
- Akordy wpisuje użytkownik lub agent albo są rozpoznawane z istniejących klipów MIDI.
- Z paska akordów można utworzyć klip MIDI.
- Piano roll domyślnie podświetla dźwięki z tonacji projektu i wyróżnia dźwięki bieżącego akordu.
- Zmiana tonacji lub akordu nie zmienia sama istniejących nut. Dopasowanie ich to osobne polecenie.
- Agent korzysta z tych informacji przy komponowaniu, a w fazie 3 Pitch Editor ocenia względem nich fałsze.

### 9.16. Widoczna automatyka

- Podczas grania suwaki, pokrętła i liczby pokazują bieżącą wartość z automatyki: w mikserze, nagłówkach ścieżek, panelu urządzeń, graficznych panelach (9.10) i masterze.
- Kontrolka sterowana automatyką ma wyraźny znacznik, więc widać, że porusza ją automatyka, a nie użytkownik.
- Po zatrzymaniu lub przewinięciu kontrolka pokazuje wartość z miejsca, w którym stoi odtwarzanie.
- Ręczne poruszenie takiej kontrolki wstrzymuje jej automatykę, a znacznik zmienia wygląd. Jednym kliknięciem można ją przywrócić. Punkty automatyki zostają nietknięte.
- Kliknięcie znacznika pokazuje odpowiednią linię automatyki na ścieżce.

### 9.17. Osobne efekty dla części instrumentu

Każdy instrument, nie tylko perkusyjny, można podzielić na części z osobnymi efektami i osobnym kanałem w mikserze.

**Instrument złożony** (wzór: Instrument Rack i Drum Rack w Abletonie)

- Składa się z warstw. Każda warstwa ma własne źródło dźwięku (dowolny wbudowany instrument lub wtyczkę VST3) i własny łańcuch efektów, wbudowanych lub VST3.
- Każda warstwa ma własną głośność, panoramę, wyciszenie, solo i sendy.
- Warstwa gra na całej klawiaturze albo tylko w wybranym zakresie klawiszy lub siły uderzenia. Przykłady: bas w lewej ręce i pad w prawej, dwa syntezatory grające razem, każdy z innymi efektami.
- **Zestaw perkusyjny** to ten sam mechanizm pokazany jako pady: jeden pad to jedna warstwa na jednym klawiszu. Pady można połączyć w grupę, w której jeden ucina drugi, na przykład zamknięty hi-hat ucina otwarty.
- Sampler z kilkoma samplami i syntezator perkusyjny (9.11) można jednym poleceniem rozłożyć na warstwy: osobna dla każdego sampla lub bębna.
- Efekty na całej ścieżce nadal działają na cały instrument.
- W mikserze ścieżkę można rozwinąć i zobaczyć osobny kanał dla każdej warstwy.

**Instrumenty VST3 z wieloma wyjściami**

- Dotyczy każdego instrumentu VST3, który ma więcej niż jedno wyjście: perkusji, samplera, syntezatora.
- Każde używane wyjście pojawia się jako osobny kanał pod ścieżką instrumentu, z nazwą podaną przez wtyczkę oraz własnymi efektami, głośnością i sendami.
- Jeśli wtyczka wysyła wszystko jednym wyjściem, interfejs mówi wprost, że rozdzielenie nie jest dostępne.

### 9.18. Sterowanie odtwarzaniem

- Przycisk Play podczas grania zmienia się w Pauzę, która zatrzymuje odtwarzanie w bieżącym miejscu.
- Stop podczas grania wraca do miejsca, z którego zaczęto grać. Stop bez grania przechodzi na początek utworu.
- Przyciski play, stop i record na klawiaturach MIDI działają jak przyciski w UI. Dotyczy to KeyLab Essential 88 i innych modeli używających popularnych standardów.

## 10. Faza 3: Pitch Editor

Cel: osoba, która słabo śpiewa, nagrywa wokal i razem z agentem AI szybko doprowadza go do użytku, nie wychodząc
z Vibe DAW. „Pitch Editor” to robocza nazwa edytora nut w nagraniach audio. Obsługuje jedną nutę naraz (wokal,
bas, solówki), bez akordów.

### 10.1. Krok 1: edycja wokalu

- **Edycja nut.** Klip audio otwiera się jako nuty w tym samym edytorze co MIDI, z tą samą siatką, skalą i skrótami. Można zmieniać wysokość, położenie i długość nut, dzielić je i łączyć.
- **Kształt nuty.** Zmniejszanie i zwiększanie wibrata oraz płynięcia wysokości, przesuwanie momentu przejścia między nutami, głośność nuty, barwa głosu (formanty).
- **Szybka korekta.** Korekta całego klipu jednym poleceniem, z suwakiem siły.
- **Zmiany zapisane w klipie.** Oryginalne nagranie pozostaje nietknięte, a zmiany można cofnąć lub porównać w A/B. Kopia klipu przenosi poprawki i można je w niej dalej zmieniać bez wpływu na pierwszy klip.
- **Zgodność z projektem.** Po zmianie tempa lub tonacji utworu poprawiony wokal idzie za nią.
- **Korekta znająca utwór.** Fałsz jest oceniany względem tonacji i akordów utworu (9.15) oraz melodii ze ścieżek MIDI, a nie tylko względem skali.
- **Melodia wzorcowa.** Użytkownik może wpisać melodię w MIDI i dociągnąć do niej wysokość nagrania, momenty przejść albo jedno i drugie.
- **Praca z agentem.** Agent może wykonać każdą z tych zmian. Jego propozycje są oznaczone na nutach, a użytkownik odsłuchuje je przed i po i przyjmuje lub odrzuca.
- **Audio na MIDI.** Z klipu audio powstaje nowa ścieżka MIDI z rozpoznanymi nutami, a oryginalny klip zostaje. Nuty zachowują położenie, długość i głośność; opcjonalnie są wyrównywane do siatki. Jeśli klip był poprawiany, ścieżka powstaje z poprawionych nut.

### 10.2. Krok 2: więcej z jednego głosu

- **Składanie z kilku podejść.** Każde podejście zapisuje się na osobnym pasku w obrębie tej samej ścieżki. Użytkownik zaznacza myszką najlepsze fragmenty, a program składa z nich jeden wokal i wygładza łączenia. Wszystkie podejścia zostają, więc wybór można zmienić. Agent może wskazać najczystsze fragmenty (wzór: Reaper).
- **Chórki i dublowanie.** Z wokalu powstają nowe ścieżki, na przykład tercja wyżej w skali. Mogą iść za późniejszymi zmianami w głównym wokalu.

### 10.3. Sprawdzanie jakości

- Rozpoznawanie nut jest testowane automatycznie: z nut MIDI powstaje dźwięk, algorytm odczytuje go z powrotem, a test porównuje wysokość, początek i długość nut. Ten sam test działa także z wibratem, płynnymi przejściami, celowym fałszem i szumem oraz na prawdziwych nagraniach śpiewu ze znanymi nutami.
- Trafność korekty jest mierzona automatycznie względem wartości docelowej.
- Naturalność brzmienia ocenia PM na własnych nagraniach.

## 11. Faza 4: automaty i instrumenty na życzenie

Cel: agent pisze skrypty, które działają dalej bez niego: natychmiast, za każdym razem tak samo i bez zużywania
subskrypcji AI. Użytkownik opisuje, czego chce, zwykłym językiem. Zasada: **ukryty jest kod, nigdy działanie.**

### 11.1. Automaty

- **Własne narzędzia** uruchamiane kliknięciem, na przykład pocięcie wokalu na sylaby i rozłożenie ich na klawiszach.
- **Strażnicy projektu** reagujący na zmiany, na przykład zestaw efektów dodawany do każdej nowej ścieżki wokalu.
- **Reakcje na dźwięk podczas grania**, na przykład gitary przycichają, gdy wchodzi wokal. Obejmuje to też modulatory parametrów w rytm utworu (wzór: Bitwig).
- **Żywe nuty**, na przykład hi-hat, który w każdym powtórzeniu gra trochę inaczej, albo arpeggia z paska akordów.
- Automat ma nazwę, opis zwykłym językiem, włącznik i kilka pokręteł.
- Wynik automatu można zamrozić w zwykłe nuty i automatykę.

### 11.2. Instrumenty i efekty na życzenie

- Użytkownik opisuje brzmienie. Agent najpierw szuka go wśród istniejących instrumentów, a jeśli nic nie pasuje, pisze nowy instrument lub efekt.
- Agent odsłuchuje wynik („uszy”) i poprawia go, zanim odda go użytkownikowi.
- Gotowy instrument lub efekt jest w przeglądarce jak każdy inny, z pokrętłami i podpisem „stworzony przez AI”. Można go użyć w innych projektach, zapisać presety i poprosić agenta o zmiany.
- Działa w czasie rzeczywistym bez trzasków, także przy eksporcie.

### 11.3. Świadomość i kontrola użytkownika

- Automat nie włącza się bez zgody użytkownika. Przed zgodą widać prostym językiem, co będzie robił.
- Ścieżka, na którą wpływa automat, ma ikonę. Kliknięcie pokazuje opis działania i pozwala go wyłączyć.
- Sterowana kontrolka ma inny znacznik niż przy zwykłej automatyce (9.16) i widać, jak się porusza.
- Jeden przycisk wyłącza wszystkie automaty naraz.
- Widać, co który automat zmienił, i można to cofnąć.
- Kod jest dostępny pod „Pokaż kod”. Dopóki projekt nie ma żadnego automatu, interfejs nic o nich nie pokazuje, a agent sam ich nie proponuje.

### 11.4. Bezpieczeństwo

- Skrypt ma dostęp tylko do projektu. Dostęp do plików i internetu wymaga zgody użytkownika.
- Automaty w projekcie otrzymanym od kogoś innego startują wyłączone.
- Nagły, bardzo głośny dźwięk jest obcinany, a skrypt, który za mocno obciąża komputer lub się zawiesza, wyłącza się z komunikatem.

## 12. Faza 2,5: pełnoprawna wersja 1

Cel: uzupełnić to, czego brakuje, żeby uznać Vibe DAW za pełnoprawną pierwszą wersję. Faza jest realizowana
po fazie 2, a przed fazami 3 i 4. Jest opisana na końcu dokumentu, żeby numery wcześniejszych sekcji się nie
zmieniły. Każda funkcja działa w UI i przez MCP, a zmiany w projekcie można cofnąć.

### 12.1. Zakładki w przeglądarce

- Lewy panel ma zakładki zamiast sekcji: Instruments, Audio Effects, Plugins, Templates i Samples.
- Zakładka Samples przejmuje przeglądarkę sampli z fazy 2 (9.5).
- Po wpisaniu tekstu w wyszukiwarkę zakładki znikają. Wyniki ze wszystkich zakładek są na jednej liście podzielonej na sekcje, bez folderów. Obok nazwy wtyczki widać firmę.
- Jeśli użytkownik nie zaznaczył żadnego wyniku, po wyczyszczeniu wyszukiwania wraca ta sama zakładka i te same otwarte foldery co przed wyszukiwaniem.
- Jeśli użytkownik zaznaczył wynik, po wyczyszczeniu wyszukiwania przeglądarka przechodzi do miejsca, w którym ten element jest. Na przykład dla wtyczki otwiera zakładkę Plugins i folder jej firmy, a wtyczka pozostaje zaznaczona i widoczna na liście.

### 12.2. Wtyczki w folderach firm

- Zakładka Plugins ma jeden folder na firmę, na przykład Melda, a w nim wszystkie jej wtyczki.
- Zapisy tej samej firmy różniące się wielkością liter lub spacjami trafiają do jednego folderu.
- Wtyczki bez podanej firmy są na najwyższym poziomie zakładki, bez folderu, pod folderami firm.

### 12.3. Szablony

**Zakładka Templates**

- Wszystkie szablony są w jednej zakładce, podzielonej na trzy sekcje: szablony projektów, szablony ścieżek i grupy wtyczek (12.5).
- W każdej sekcji użytkownik sam układa szablony w foldery: tworzy je, zmienia im nazwy, usuwa, zagnieżdża i przeciąga do nich szablony. Szablon może też być poza folderem.
- Przy zapisywaniu szablonu można od razu wybrać folder. Szablon można zmienić z nazwy, nadpisać i usunąć.
- Usunięcie folderu z szablonami wymaga potwierdzenia.

**Szablony ścieżek**

- Dowolną ścieżkę można zapisać jako szablon i później dodać ją do dowolnego projektu.
- Szablon zapamiętuje głośność, panoramę, wybrane wejście, wszystkie efekty z ustawieniami, instrument (na ścieżce MIDI) oraz nazwę i kolor ścieżki. Sample użyte w samplerze są kopiowane razem z szablonem.
- Szablon nie zawiera klipów ani automatyki.
- Wysyłki na ścieżki powrotne są zapamiętywane po nazwie. Jeśli w projekcie nie ma ścieżki powrotnej o tej nazwie, wysyłka jest pomijana.
- Szablon zapisuje się z menu pod prawym przyciskiem myszy na ścieżce, a dodaje podwójnym kliknięciem lub przeciągnięciem z przeglądarki.
- Jeśli na komputerze brakuje wejścia lub wtyczki z szablonu, ścieżka i tak powstaje, a program mówi, czego brakuje.

**Szablony całego projektu**

- Cały projekt można zapisać jako szablon. Nowy projekt z szablonu to jego kopia, więc zmiany w niej nie wpływają na szablon.
- Szablon zawiera wszystko, co jest w projekcie: ścieżki z efektami, ścieżki powrotne, master, tempo, tonację, sekcje oraz klipy MIDI i audio z automatyką.
- Szablon nie zawiera wersji projektu. Nowy projekt zaczyna z pustą listą wersji i pustą historią cofania.
- Pliki audio użyte w klipach i samplerze są kopiowane do szablonu, więc działa on także po usunięciu oryginalnego projektu.
- Szablon zapisuje się z menu File, a wybiera podwójnym kliknięciem w zakładce Templates albo przy tworzeniu nowego projektu, obok pustego projektu. Jeśli otwarty projekt ma niezapisane zmiany, program najpierw pyta, co z nimi zrobić.
- Jeden szablon można ustawić jako domyślny dla nowych projektów.

### 12.4. Foldery z wtyczkami

- W ustawieniach jest lista folderów, w których program szuka wtyczek VST3. Foldery można dodawać i usuwać.
- Przycisk „Znajdź wtyczki na komputerze” szuka plików .vst3 na dyskach lokalnych, z pominięciem folderów systemowych. Pokazuje foldery, w których są wtyczki, razem z ich liczbą, a użytkownik zaznacza, które dodać.
- Szukanie na komputerze i zwykłe skanowanie wtyczek działają w tle, więc w tym czasie można normalnie pracować. Szukanie pokazuje postęp i można je przerwać.
- Program obsługuje tylko VST3. Na dole tych ustawień jest krótki tekst: „Vibe DAW nie obsługuje wtyczek VST2”.

### 12.5. Grupy wtyczek na ścieżce

- Kilka sąsiednich urządzeń na ścieżce można połączyć w grupę. Dźwięk przechodzi przez nie po kolei, tak jak przed zgrupowaniem.
- Grupa może zawierać wtyczki VST3 i wbudowane efekty, a na ścieżce MIDI także instrument.
- Grupę tworzy się z zaznaczonych urządzeń skrótem Ctrl+G lub z menu pod prawym przyciskiem myszy. Tak samo można ją rozgrupować. Urządzenia można przeciągać do grupy i z niej.
- Grupa ma nazwę i kolor. Można ją zwinąć, wyłączyć jednym kliknięciem, przesunąć, skopiować i usunąć w całości.
- Grupę można zapisać jako szablon i dodać do dowolnej ścieżki z zakładki Templates. Dodana grupa jest niezależną kopią, więc zmiany w niej nie wpływają na szablon.

### 12.6. Nazwa klipu

- Klawisz F2 na zaznaczonym klipie pozwala wpisać nazwę bezpośrednio na nim, tak jak na ścieżce. Uzupełnia to polecenie z menu klipu (9.13).

### 12.7. Kolejność ścieżek w mikserze

- Mikser pokazuje ścieżki w tej samej kolejności co widok ścieżek, razem ze ścieżkami powrotnymi. Master pozostaje na końcu.

### 12.8. Ostatnio otwierane projekty

- W menu File jest lista do 10 ostatnich projektów, od najnowszego. Kliknięcie otwiera projekt (wzór: Ableton).
- Po najechaniu myszą widać pełną ścieżkę pliku, a listę można wyczyścić.
- Jeśli otwarty projekt ma niezapisane zmiany, program najpierw pyta, co z nimi zrobić.
- Jeśli pliku już nie ma, program mówi o tym i proponuje usunięcie go z listy.

### 12.9. Wystukiwanie tempa

- Obok pola BPM jest przycisk Tap. Użytkownik klika go w rytm, a program ustawia tempo projektu na podstawie odstępów między kliknięciami.
- Tempo jest liczone jako średnia z ostatnich kliknięć i zmienia się na bieżąco, zaokrąglone do pełnych BPM. Działa to także podczas odtwarzania.
- Po dwóch sekundach przerwy wystukiwanie zaczyna się od nowa. Cała seria kliknięć to jeden krok cofania.
- Przycisk tap tempo na klawiaturze MIDI działa jak przycisk w UI, na tej samej zasadzie co play, stop i record (9.18). Dotyczy to KeyLab Essential 88 i innych modeli, które wysyłają naciśnięcie tego przycisku do programu.

### 12.10. Wibrato i płynne przejścia w syntezatorze

- Wbudowany syntezator dostaje LFO, czyli powolną falę, która sama porusza dźwiękiem. Użytkownik wybiera, co ma się zmieniać: wysokość (wibrato), głośność (tremolo) lub filtr.
- LFO ma kształt fali, szybkość, głębokość i opóźnienie, po którym efekt narasta. Szybkość można ustawić swobodnie albo w wartościach nutowych, zgodnie z tempem projektu.
- Glide sprawia, że wysokość płynnie przechodzi z jednej nuty do następnej. Użytkownik ustawia czas przejścia i wybiera, czy działa ono zawsze, czy tylko między nutami, które na siebie zachodzą.
- Do glide syntezator ma tryb jednogłosowy, w którym gra naraz tylko jedna nuta.
- Domyślnie wszystko jest wyłączone, więc istniejące projekty i brzmienia grają tak samo jak wcześniej.
- Panel syntezatora (9.10) pokazuje falę LFO i pozwala ustawić ją myszą.

### 12.11. Limiter i nasycenie

- Dwa nowe wbudowane efekty, które można dodać na każdą ścieżkę, grupę i master. Oba mają panel z wykresem na żywo, jak pozostałe urządzenia (9.10).
- Limiter nie pozwala, żeby dźwięk przekroczył ustawiony poziom, i pozwala bezpiecznie podgłośnić cały utwór przed eksportem. Ma wzmocnienie, maksymalny poziom i czas powrotu, a panel pokazuje, o ile dźwięk jest ściszany.
- Nasycenie (Saturator) dodaje ciepła, brudu lub mocnego przesteru. Ma siłę, kilka charakterów do wyboru, barwę, proporcję dźwięku czystego i zmienionego oraz głośność na wyjściu. Panel pokazuje krzywą zniekształcenia.
- Oba efekty mają po kilka gotowych ustawień na start.
