# Dobre praktyki ustawień kamery USB (UVC) pod stream

Research z 2026-12-11 (podstawa opisów we wtyczce i przyszłych presetów). Liczby to reguły praktyczne;
producenci nie podają uniwersalnych wartości. Dla Gamma, Hue, Saturation i Sharpness brak autorytatywnych
źródeł z konkretami: zalecenie to zostawić domyślne.

Źródła: [Logitech](https://www.logitech.com/en-gb/discover/a/optimize-webcam-settings),
[Elgato: Camera Hub](https://help.elgato.com/hc/en-us/articles/4405055113357-Elgato-Facecam-Camera-Hub-Settings-Overview),
[Elgato: Facecam 4K](https://www.elgato.com/explorer/products/camera/best-quality-with-facecam-4k/),
[OBS Forum: Getting the most out of your webcam](https://obsproject.com/forum/threads/getting-the-most-out-of-your-webcam.1036/),
[Microsoft: Exposure](https://learn.microsoft.com/en-us/windows-hardware/drivers/stream/ksproperty-cameracontrol-exposure),
[Microsoft: Video quality](https://learn.microsoft.com/en-us/windows/win32/directshow/configure-the-video-quality),
[OBS Forum: exposure resetting](https://obsproject.com/forum/threads/webcam-camera-control-exposure-not-working-or-resetting.131179/).

## Kolejność ustawiania

1. **Światło**: główne źródło z przodu/z boku, stałe, nie mieszać z oknem. Największa różnica.
2. **Rozdzielczość i FPS** w OBS (od FPS zależy najdłuższy czas naświetlania).
3. **Antymigotanie 50 Hz** (Polska/Europa).
4. **Ekspozycja ręcznie**: krótsza niż klatka; w PL wielokrotność 1/100 s (1/50, 1/100).
5. **Gain** jak najniżej, tylko do dociągnięcia jasności.
6. **Balans bieli**: auto, poczekaj, wyłącz auto; korekta na białej kartce, sprawdź skórę.
7. **Ostrość (fokus)** ręcznie.
8. Na końcu ewentualnie kontrast, gamma, ostrość obrazu. Jasność, odcień, nasycenie: zostaw.

## Ustawienia

| Ustawienie | Co robi | Reguła | Typowy błąd |
|---|---|---|---|
| Ekspozycja | czas zbierania światła; wartość n = 2^n s (-5 = 1/32, -6 = 1/64, -7 = 1/128) | ręcznie, krótsza niż klatka (30 FPS: < 1/30 s); w PL najbliżej 1/50 lub 1/100 | za długi czas: spadek FPS, rozmyty ruch, pasy |
| Gain | elektroniczne wzmocnienie (jak ISO): jaśniej, ale szum | 0-25% zakresu; najpierw światło | gain jako główne źródło jasności |
| Balans bieli | jaka temperatura światła ma być „białą”; za niska wartość = obraz niebieski, za wysoka = pomarańczowy | ręcznie przy stałym świetle; LED: wartość z lampy (zwykle 4000-5600 K) | auto za ciepłe pod żarówką |
| Jasność | cyfrowo dodaje stałą do obrazu | zostaw domyślną; jasność rób światłem i ekspozycją | rozjaśnianie ciemnego pokoju: szary, płaski obraz |
| Kontrast | różnica jasne/ciemne | domyślny, ewentualnie lekko w górę, gdy obraz płaski | za wysoki: utracone cienie |
| Nasycenie | intensywność kolorów | domyślne | za wysokie: czerwona skóra |
| Odcień | obraca wszystkie kolory na kole barw | zostaw 0; kolor poprawiaj balansem bieli | zielonkawy/różowy obraz |
| Ostrość obrazu | cyfrowe wyostrzanie krawędzi | do ok. 50%, stream i tak gubi detale | halo i szum |
| Gamma | jasność półtonów (twarz), bez ruszania czerni i bieli | domyślna; lekko w górę, gdy twarz ciemna, a światła brak | wyblakły obraz |
| Kompensacja podświetlenia | przy auto-ekspozycji mierzy światło na środku: rozjaśnia twarz przy oknie za plecami, tło może się przepalić | tylko przy auto i oknie za plecami; przy ręcznej ekspozycji wyłącz | włączona przy ręcznej ekspozycji: pływa jasność |
| Antymigotanie | dopasowuje automatyczną ekspozycję do sieci, żeby nie było pasów | 50 Hz w PL; działa tylko przy auto-ekspozycji | fabryczne 60 Hz |
| Fokus | ostrość obiektywu | wyłącz auto; od skrajnego w prawo przesuwaj w lewo, aż oczy ostre | autofokus „poluje” przy gestach |
| Zoom | zwykle cyfrowe przycięcie | minimum; lepiej przysunąć kamerę | duży zoom przy 720p |

## Presety (zmiany względne: liczby różnią się między modelami)

- **Dzień przy oknie**: ekspozycja auto lub krótsza ręczna, gain minimum, balans bieli auto (zmienia się w ciągu
  dnia); kompensacja podświetlenia tylko tyłem do okna.
- **Wieczór, ciepła lampa**: ekspozycja ręcznie ok. 1/50 s, gain 20-40%, balans bieli ręcznie (auto zwykle za ciepłe).
- **Lampa LED**: ekspozycja ręcznie, krótszy czas, gain 0-10%, balans bieli z lampy. Najczystszy obraz.
- **Mało światła**: najdłuższa ekspozycja, na jaką pozwala FPS, gain 40-60%, gamma lekko w górę; najpierw dodaj
  światło.

## Co robią tanie kamery

- Przyjmują, ale **ignorują ręczną ekspozycję** albo resetują ją po restarcie (stąd ponowne wgrywanie we wtyczce).
- Auto balans bieli za ciepły pod żarówką.
- Auto ekspozycja zbija FPS do 15-20 w półmroku.
- Autofokus poluje przy gestach.
- Zawyżona domyślna ostrość obrazu.
- Suwak „jasność” bywa w praktyce gainem.
- Niektóre zmiany widać dopiero po przełączeniu trybu źródła.
