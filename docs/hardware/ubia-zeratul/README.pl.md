# Kamera solarna UBIA / UBox „Zeratul” bez chmury

English version: [README.md](README.md)

Ta instrukcja uwalnia od chmury kamerę obrotową z baterią i panelem słonecznym,
która fabrycznie działa tylko z aplikacją **UBox**. Po przeróbce działa na
niej [thingino](https://thingino.com): obraz (RTSP i ONVIF) jest dostępny w Twojej
sieci, kamera nagrywa na własną kartę i współpracuje z Home Assistant. Na baterii śpi i
budzi się, gdy czujnik wykryje ruch.

- [Czy to moja kamera?](#czy-to-moja-kamera)
- [Co działa](#co-działa)
- [Zanim zaczniesz](#zanim-zaczniesz)
- [Krok 1: kabel szeregowy i logowanie](#krok-1-kabel-szeregowy-i-logowanie)
- [Krok 2: kopia fabrycznego oprogramowania](#krok-2-kopia-fabrycznego-oprogramowania)
- [Krok 3: wgranie nowego oprogramowania](#krok-3-wgranie-nowego-oprogramowania)
- [Krok 4: WiFi i pierwsze logowanie](#krok-4-wifi-i-pierwsze-logowanie)
- [Krok 5: śledzenie osób (opcjonalnie)](#krok-5-śledzenie-osób-opcjonalnie)
- [Krok 6: Home Assistant](#krok-6-home-assistant)
- [Krok 7: oszczędzanie energii](#krok-7-oszczędzanie-energii)
- [Aktualizacja](#aktualizacja)
- [Gdy coś pójdzie nie tak](#gdy-coś-pójdzie-nie-tak)
- [Własne budowanie](#własne-budowanie)

Jak części kamery rozmawiają ze sobą, opisuje [PROTOCOL.md](PROTOCOL.md) (po angielsku).

## Czy to moja kamera?

| Część | Co to jest |
|---|---|
| Aplikacja i chmura | UBox, UBIA (ubianet) |
| Nazwa na konsoli szeregowej | `Zeratul` |
| Procesor | Ingenic T40N, fabryczny Linux 4.4.94 |
| Pamięć | 16 MB SPI NOR |
| Obiektywy | dwa sensory GalaxyCore GC2063, 1080p: jeden za ruchomym obiektywem z zoomem, drugi nieruchomy, szeroki |
| WiFi | HiSilicon Hi3861L na SDIO, z własnym oprogramowaniem |
| Zasilanie | bateria, panel słoneczny lub USB; pilnuje go mały układ (MCU) na porcie szeregowym |
| Reszta | silniki obrotu i pochylenia, czujnik ruchu PIR, światło białe i podczerwień, mikrofon, głośnik, gniazdo karty |

Sama obudowa niczego nie dowodzi, bo w takiej samej sprzedawane są kamery z inną
elektroniką. W kroku 1 sprawdź procesor i układ WiFi. **Przy innych
częściach nie wgrywaj tego obrazu.** Wszystko powstało na jednym egzemplarzu;
mogą istnieć inne wersje.

## Co działa

Używane na co dzień na tym jednym egzemplarzu:

- oba obiektywy naraz przez RTSP, każdy 1920x1080, 15 klatek na sekundę
- obrót, pochylenie, zoom optyczny i autofokus przez ONVIF i ze strony kamery
- białe światło, podczerwień, filtry dzień/noc
- nasłuch przez mikrofon
- nagrywanie obu obiektywów na kartę i strona do przeglądania nagrań
- poziom baterii, zasilanie z kabla i miejsce na karcie w Home Assistant
- śledzenie osoby głowicą i zoomem (wymaga [plików z własnej kopii](#krok-5-śledzenie-osób-opcjonalnie))
- sen na baterii i budzenie czujnikiem ruchu albo z Home Assistant

Niedokończone lub niesprawdzone:

- **Obraz do pobrania jako całość.** Kamera, na której to powstało, ma starszy obraz
  z tego repozytorium i te same programy dograne osobno. W opisie wydania jest
  napisane, czy obraz został już sprawdzony.
- Rozmowa przez głośnik: głośnik gra, ale prawdziwej rozmowy nie sprawdzono.
- Cała noc na baterii i zima.
- Na ruchomym obiektywie świecą tylko 2 z 6 diod podczerwieni.
- Strona konfiguracji przez WiFi, znana z innych kamer thingino, tu nie działa.
  Sieć podaje się plikiem na karcie albo przez kabel szeregowy.

## Zanim zaczniesz

Potrzebne są:

- przejściówka USB–szeregowa na **3,3 V** (CP2102 lub podobna), trzy cienkie przewody i lutownica
- karta microSD sformatowana jako **FAT32** (nie exFAT)
- zasilanie kamery z kabla przez cały czas, nie sama bateria
- komputer z programem terminalowym i czytnikiem kart

> [!CAUTION]
> - Fabryczne oprogramowanie i aplikacja UBox przestaną działać. Powrót umożliwia tylko
>   kopia z kroku 2. **Nie pomijaj jej**: każda kamera ma w niej własne klucze.
> - Brak prądu w trakcie zapisu zostawia kamerę, która się nie uruchomi. Wtedy pomaga
>   już tylko programator z klipsem na układ pamięci.
> - Trzeba otworzyć obudowę, więc gwarancja przepada. Robisz to na własne ryzyko.
> - Pola szeregowe są w **ruchomej głowicy**. Przy pierwszym starcie nowego
>   oprogramowania głowica sama się obraca i zerwie przewody. Odłącz je na czas, patrz krok 3.
> - Wcześniej nie aktualizuj kamery w aplikacji UBox. Nowsze oprogramowanie mogło
>   zamknąć to wejście.

## Krok 1: kabel szeregowy i logowanie

1. Otwórz głowicę i znajdź pola szeregowe obok procesora. Połącz `GND` z `GND`, `TX`
   przejściówki z `RX` kamery, a `RX` z `TX`.
   **Nie podłączaj pinu 3,3 V ani 5 V z przejściówki.**
2. Otwórz port z prędkością 115200, 8N1:

   ```bash
   screen /dev/ttyUSB0 115200
   ```

   (na Macu `/dev/cu.usbserial-…`, w Windows PuTTY i port COM)
3. Skopiuj na kartę SD pliki [`hold-stock.sh`](hold-stock.sh),
   [`backup-stock.sh`](backup-stock.sh) i [`flash-from-stock.sh`](flash-from-stock.sh)
   z wydania albo z tego katalogu.
4. Włóż kartę, podłącz kamerę i poczekaj na tekst. Naciśnij Enter i zaloguj się jako
   `root` z hasłem `root`. Program kamery wypisuje swoje komunikaty bez przerwy; pisz
   mimo to.
5. Fabryczny system potrafi restartować się co kilka minut. To polecenie zatrzymuje jego
   programy i utrzymuje kamerę włączoną, aż odłączysz prąd:

   ```sh
   sh /media/sd/hold-stock.sh
   ```

   Konsola robi się wtedy też cicha.
6. Sprawdź, czy to właściwa kamera:

   ```sh
   uname -r; cat /proc/mtd; lsmod; mount
   ```

   Powinny być widoczne: jądro `4.4.94`, partycja o rozmiarze `01000000` (cały układ, tu
   `mtd11`), moduł `hichannel` (Hi3861L) i karta w `/media/sd`.

Jeśli kamera zrestartuje się wcześniej, zacznij znowu od punktu 4.

## Krok 2: kopia fabrycznego oprogramowania

1. Na konsoli szeregowej:

   ```sh
   sh /media/sd/backup-stock.sh
   ```

   Skrypt odczytuje układ, zapisuje `stock-backup.bin` (16 MB) i porównuje oba. Idź
   dalej dopiero, gdy zobaczysz `BACKUP OK`.
2. Skopiuj `stock-backup.bin` i `stock-backup.bin.md5` na komputer i w drugie miejsce.
   Zostaw je też na karcie, następny krok ich wymaga.

> [!WARNING]
> Nigdy nie publikuj tego pliku. Zawiera hasło do Twojego WiFi otwartym tekstem
> i identyfikator kamery w chmurze.

## Krok 3: wgranie nowego oprogramowania

Fabrycznego programu rozruchowego nie da się zatrzymać z konsoli, więc obraz zapisuje się
z działającego systemu fabrycznego. To możliwe, bo działa on z pamięci RAM.

1. Pobierz ze [strony wydań](https://github.com/longhorm1/thingino-firmware/releases)
   tego repozytorium, z najnowszego wydania o nazwie *UBIA Zeratul*, pliki
   `thingino.bin` i `thingino.bin.md5`. Skopiuj oba na kartę.
2. Utwórz na karcie także plik `uenv.txt` z nazwą i hasłem swojej sieci 2,4 GHz (zwykły
   tekst, UTF-8, nic więcej w środku):

   ```
   wlan_ssid=NazwaSieci
   wlan_pass=HasloSieci
   ```

3. Włóż kartę do kamery, podłącz zasilanie z kabla i zaloguj się na konsoli.
4. Najpierw kontrola, która niczego nie zmienia:

   ```sh
   sh /media/sd/flash-from-stock.sh check
   ```

   Musi pojawić się `CHECK OK`. Skrypt odmawia, gdy obraz jest uszkodzony, układ ma
   inny rozmiar albo na karcie nie ma dobrej kopii.
5. Teraz właściwy zapis:

   ```sh
   sh /media/sd/flash-from-stock.sh write
   ```

   Po komunikacie `Writing in the background` kabel szeregowy nie jest już potrzebny.
   **Odłącz teraz przewody od kamery**: przy pierwszym starcie głowica jedzie do
   końca w każdą stronę. Luźny przewód na `RX` może też zatrzymać nowy program
   rozruchowy, bo ten bierze zakłócenia za naciśnięty klawisz.
6. **Nie odłączaj prądu.** Zapis trwa kilka minut, potem kamera restartuje się sama. Pierwszy
   start trwa dłużej niż następne, daj jej 5 minut.

Przebieg jest potem zapisany na karcie w pliku `flash.log`. Dobry kończy się linią
`FLASH OK, restarting`.

## Krok 4: WiFi i pierwsze logowanie

1. Kamera czyta `uenv.txt` z karty i łączy się z Twoją siecią. Jej adres znajdziesz w routerze;
   nazwa zaczyna się od `ing-ubia-zeratul-`. Ustaw tam dla niej stały adres, będzie potrzebny.
2. Otwórz w przeglądarce `https://ADRES`. Certyfikat jest własny, więc przeglądarka
   ostrzega. Zaloguj się jako `root` z hasłem `root`.
3. **Od razu zmień hasło**, do tego czasu kamera stoi otworem. Przez SSH
   (`ssh root@ADRES`) kamera sama prosi o nowe hasło przy pierwszym logowaniu.
4. Ustaw w ustawieniach swoją strefę czasową.
5. Skasuj `uenv.txt` z karty, bo jest w nim hasło do Twojej sieci.

Po 5 minutach nie ma sieci? Ping niczego tu nie dowodzi, bo układ WiFi odpowiada na niego sam,
nawet gdy kamera wisi. Jeśli strona też się nie otwiera, podłącz kabel szeregowy (uważaj na
ruch głowicy), zaloguj się jako `root` / `root` i ustaw sieć ręcznie:

```sh
wlan configure 'NazwaSieci' 'HasloSieci'
cat /tmp/hi3861_status
```

Po kilku sekundach drugie polecenie musi pokazać `STATE=CONNECTED`. Działa tylko 2,4 GHz.

Adresy obrazu. Użytkownik i hasło dla RTSP i ONVIF to na początku `thingino` i `thingino`;
je też zmień na stronie kamery:

| Adres | Obraz |
|---|---|
| `rtsp://ADRES/ch0` | ruchomy obiektyw, 1080p |
| `rtsp://ADRES/ch1` | ruchomy obiektyw, mały |
| `rtsp://ADRES/ch2` | nieruchomy obiektyw, 1080p |
| `rtsp://ADRES/ch3` | nieruchomy obiektyw, mały |
| `https://ADRES/nagrania.html` | nagrania z karty |

Nagrywanie zaczyna się samo, gdy w kamerze jest karta FAT32 i zegar jest ustawiony. Gdy
brakuje miejsca, znikają najstarsze nagrania.

Jeśli kamera wisi do góry nogami i obraz Ci nie odpowiada, odwróć go w ustawieniach obrazu.

## Krok 5: śledzenie osób (opcjonalnie)

Moduł rozpoznający ludzi należy do producenta kamery i nie wolno go rozdawać. Jest jednak
w Twojej własnej kopii. Na komputerze z pakietem `squashfs-tools`:

```bash
unsquashfs -d stock -o 8126464 stock-backup.bin lib/libvenus.so lib/libpersonDet_inf.so lib/person_det_2M.bin
```

```bash
scp -O stock/lib/libvenus.so stock/lib/libpersonDet_inf.so stock/lib/person_det_2M.bin root@ADRES:/usr/lib/ubia/
```

Zrestartuj kamerę. Reszta działa bez tych plików. Bez nich śledzenie pokazuje błąd,
a sen opiera się tylko na czujniku ruchu.

Gdy nieruchomy obiektyw nie odpowiada, śledzenie działa na samym ruchomym. Zauważa wtedy tylko osoby
w swoim kadrze, a gdy kogoś zgubi, obraca się raz w stronę, w którą ta osoba szła,
i po 15 sekundach (zamiast po minucie) wraca na domek.

## Krok 6: Home Assistant

**Obraz i sterowanie.** Dodaj integrację *ONVIF* z adresem kamery, portem 80 oraz
użytkownikiem i hasłem ONVIF (patrz krok 4). Pojawią się dwie kamery: profil 0 to ruchomy
obiektyw, profil 1 nieruchomy.

Wszystko, co kamera potrafi, jest dostępne jako preset ONVIF, więc działa też z innymi
programami:

| Preset | Co robi |
|---|---|
| 0 | powrót na pozycję domową |
| 98 | zapis obecnej pozycji i zoomu jako domowej |
| 90 / 91 | białe światło włącz lub wyłącz / wyłącz |
| 92 / 93 / 94 | tryb nocny automatyczny / włączony / wyłączony |
| 95 / 96 / 97 | najlepsza jakość ruchomego / nieruchomego obiektywu / zwykła |
| 99 / 100 / 101 | obrót wolny / średni / szybki |
| 102 / 103 | śledzenie osób włącz / wyłącz |
| 104 / 105 | oszczędzanie energii włącz / wyłącz |
| 106 | naucz się ostrości w całym zakresie albo przerwij naukę |

```yaml
action: onvif.ptz
target: { entity_id: camera.CAMERA_profile_0 }
data: { move_mode: GotoPreset, preset: PresetToken_90, speed: 0.5 }
```

**Ostrość.** Kamera pamięta, gdzie obraz był ostry, dla każdego oglądanego miejsca i zoomu,
i następnym razem ustawia to od razu; potem robi tylko krótką poprawkę. Preset 106 (na karcie:
*Naucz ostrości od nowa*) objeżdża cały zakres i uczy się go za jednym razem. Trwa to około
20 minut, najlepiej za dnia, a głowica sama się wtedy obraca i przybliża; ręczny obrót przerywa
naukę. Powtórz ją po przestawieniu kamery. Lista jest w `/etc/ubia-focus.map`.

**Bateria, karta i przyciski.** Pliki są w katalogu [home-assistant/](home-assistant/):

1. `ubia_camera.yaml` skopiuj do `config/packages/`. Zmień dwie oznaczone wartości.
   Pierwsze linie mówią, co musi być w `configuration.yaml`.
2. Katalog [`ubia_standby`](../../../package/hi3861-ubia/home-assistant/ubia_standby)
   skopiuj do `config/custom_components/`. Potrzebny jest tylko do oszczędzania energii;
   bez niego usuń z pliku blok `ubia_standby:`.
3. `kamera-ptz-card.js` skopiuj do `config/www/`. W *Ustawienia → Dashboardy → Zasoby* dodaj
   `/local/kamera-ptz-card.js?v=1` jako moduł JavaScript.
4. Zrestartuj Home Assistant, potem wklej `dashboard.yaml` jako widok i wpisz swoje encje.
5. Przez SSH podaj kamerze, dokąd ma wysyłać stan:

   ```sh
   echo 'URL=http://HOME-ASSISTANT:8123/api/webhook/TWOJ-WYMYSLONY-ID' >/etc/ubia-battery.conf
   chmod 600 /etc/ubia-battery.conf
   /etc/init.d/S62ubia-battery restart
   ```

Po minucie widać baterię. Przeglądarka daje mikrofon tylko stronom otwartym przez HTTPS.

## Krok 7: oszczędzanie energii

Przy włączonym oszczędzaniu kamera na baterii śpi, dopóki nic się nie dzieje. Czujnik
ruchu ją budzi, kamera nagrywa oba obiektywy i około minuty po ostatnim ruchu znów zasypia.
Przy zasilaniu z zewnątrz nie zasypia, chyba że bateria i tak spada, jak przy panelu
słonecznym zimą. Kamera zauważa to po około 35 minutach i wtedy śpi jak na baterii, dopóki
ładowarka albo słońce nie nadrobią strat.

W czasie snu działa tylko układ WiFi, a on wymaga serwera, do którego się zgłasza. Bez
niego restartuje kamerę w ciągu pół minuty. Takim serwerem jest `ubia_standby` w Home Assistant.

> [!IMPORTANT]
> Serwer potrzebuje **drugiego adresu**, innego niż adres Home Assistant. Gdy układ pozna
> serwer, zatrzymuje dla siebie wszystkie pakiety z tego adresu i Home Assistant nie
> otworzyłby już obrazu. Wybierz wolny adres spoza puli DHCP. `ubia_standby` sam dodaje go
> do karty sieciowej i słucha tam na porcie 443. W Dockerze Home Assistant potrzebuje do
> tego sieci hosta.

Wpisz ten adres w `ubia_camera.yaml` i w kamerze, potem włącz tryb:

```sh
echo 'SERVER=192.0.2.10' >/etc/ubia-eco.conf
/etc/init.d/S64ubia-eco on
```

(`192.0.2.10` to przykład). Później służy do tego przycisk na karcie albo preset 104.

Zmierzone na jednym egzemplarzu:

| | |
|---|---|
| nagranie rusza po ruchu | ok. 9 s po włączeniu się kamery |
| sieć po ruchu | ok. 5 s |
| stan w Home Assistant po ruchu | ok. 17 s |
| budzenie z Home Assistant | 56 i 73 s |
| powrót do snu | ok. 60 s po ostatnim ruchu |

Kto ogląda podgląd, utrzymuje kamerę włączoną do 10 minut. Szybszego budzenia przez sieć nie
udało się znaleźć.

## Aktualizacja

Ustawienia są zapisane w kamerze, więc aktualizacja powinna podmienić tylko system. Jądro
i system muszą pochodzić z **tego samego** budowania. Tu robiło się to przez `flashcp` obu
części z pamięci RAM po SSH, a przy tym łatwo o błąd.

Prosto i w całości, ale **z utratą wszystkich ustawień**: skopiuj nowy `thingino.bin` na
kartę FAT32 pod nazwą `autoupdate-full.bin`, sprawdź, że nie ma na niej pliku
`autoupdate-full.done`, i zrestartuj kamerę podłączoną do prądu. Potem przejdź do kroku 4;
na karcie niech będzie też `uenv.txt`. (To zwykły sposób thingino. Na tej kamerze nie był
jeszcze próbowany).

## Gdy coś pójdzie nie tak

| Co widać | Dlaczego i co pomaga |
|---|---|
| W `flash.log` jest `WRITING FAILED` | Nie odłączaj prądu. System nadal działa z pamięci RAM; zaloguj się na konsoli i powtórz linię `flashcp` z tego pliku. |
| Kamera nie startuje, konsola stoi na `=>` | Coś na polu `RX` wyglądało jak klawisz. Odłącz przewód albo wpisz `boot`. Zapobieganie: `echo 'bootdelay -2' >/tmp/e; fw_setenv -s /tmp/e`. Od tej chwili konsola nie zatrzyma już startu; może to zmienić karta z plikiem `uenv.txt` i linią `bootdelay=1`. |
| Startuje, ale nie działa | Karta z `autoupdate-full.bin`, jak w części [Aktualizacja](#aktualizacja). |
| Konsola w ogóle milczy | Uszkodzony program rozruchowy. Zapisz obraz albo swoją kopię programatorem (CH341A, 3,3 V) z klipsem. |
| Ping działa, strona nie | Układ WiFi odpowiada sam. Odłącz prąd na 10 s. |
| Restart co 5 minut | Układ zasilania nie dostał odpowiedzi. Musi działać `hi3861-ubia`: `pidof hi3861-ubia`. |
| Po restarcie nie ma WiFi | Restartuj poleceniem `reboot`, ono przechodzi przez układ zasilania. |
| Zła godzina | Układ WiFi połyka odpowiedzi NTP. Kamera bierze czas przez HTTP i potrzebuje do tego internetu; można go też ustawić ręcznie. |
| Brak obrazu po zapisie ustawień wideo | Przy dwóch obiektywach obraz może wystartować tylko raz na uruchomienie, więc kamera sama się restartuje. Poczekaj minutę. |
| Brak obrazu z nieruchomego obiektywu, w logu „the fixed lens does not answer” | Sensor nie odzywa się na i2c3: sprawdź jego taśmę, przy odłączonej baterii. Do tego czasu kamera działa na samym ruchomym obiektywie i przy każdym starcie próbuje znów obu. |
| Fioletowy obraz przez kilka sekund | Zgubione linie ruchomego obiektywu. Leczy to `S32ubia-csi`; sprawdź, czy się uruchomił. |
| Kamera nie zasypia | Zasilanie z kabla, ktoś ogląda albo brak serwera: `cat /run/ubia-eco.state /tmp/hi3861_status`, `logread \| grep -i eco` |

**Powrót do fabrycznego oprogramowania:** skopiuj swój `stock-backup.bin` na kartę FAT32 jako
`autoupdate-full.bin` i zrestartuj kamerę. Program rozruchowy zapisze go na cały układ.
Powinno to działać tak samo jak aktualizacja, ale na tej kamerze nikt tego nie próbował.
Programator działa zawsze.

## Własne budowanie

Płytka to `ubia_zeratul_t40n_gc2063_hi3861`, gałąź `zeratul`.

- Na GitHubie: zrób fork repozytorium, otwórz *Actions → firmware-stable → Run workflow*,
  gałąź `zeratul`, lista płytek `ubia_zeratul_t40n_gc2063_hi3861`, maszyna `x86_64`, bez
  wydania. Trwa to około 20 minut.
- Na własnym Linuksie: patrz [docs/build](../../build/).

Gdzie co jest:

| Katalog | Co |
|---|---|
| `configs/cameras/ubia_zeratul_t40n_gc2063_hi3861` | piny, sensory, drzewo urządzeń |
| `package/hi3861-ubia` | WiFi, układ zasilania, sen, zegar, `ubia_standby` |
| `package/ubia-lens` | zoom, ostrość, głowica, światła, nagrywanie, śledzenie, oszczędzanie |
| `package/wifi-hi3861l`, `package/all-patches/linux/4.4.94/t40` | sterownik układu WiFi i poprawki SDIO |

## Podziękowania

Dla [thingino](https://github.com/themactep/thingino-firmware) i twórców pakietu
[Ingenic SDK](https://github.com/thingino/ingenic-sdk) oraz dla jake5253 za
[sterownik Hi3861L](https://github.com/jake5253/thingino-hi3861), na którym opiera się tutejsze WiFi.

UBox i UBIA to nazwy należące do ich właścicieli. Ten projekt nie ma z nimi nic wspólnego.
