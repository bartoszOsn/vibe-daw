# Vibe DAW — wymagania produktowe (PRD)

Właściciel: Bartek (Product Manager). Agenci nie edytują tego pliku; propozycje zmian trafiają do
sekcji „Questions for PM” w `docs/PROGRESS.md`.

Wersja: 1.0 (2026-12-18)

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

## 5. Poza MVP (później)

- Import i eksport projektów Abletona (mocne nice to have).
- Kreator „połącz z AI”.
- Czat z AI wbudowany w DAW.
- Obsługa ChatGPT (wymaga zdalnego serwera MCP).
- Generowanie audio modelem text-to-audio.
- Katalog brzmień: indeks wtyczek i presetów użytkownika z automatycznymi opisami, dostępny dla agenta i człowieka (pomysł do rozważenia).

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
