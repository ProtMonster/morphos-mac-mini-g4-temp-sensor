# morphos-mac-mini-g4-temp-sensor

**maxtempd**: MorphOS szenzor-daemon a Mac mini G4 hőmérséklet-szenzorához.

*[English version](README.md)*

Kis MorphOS daemon, amely láthatóvá teszi a rendszer számára a **Mac mini G4**
hőmérséklet-szenzorát (Maxim MAX6642). Két hőmérséklet-szenzort regisztrál a
`sensors.library`-ben, így bármelyik szenzorkliens (SensorsList, screenbar
modulok stb.) ki tudja jelezni a CPU és az alaplap hőmérsékletét.

A Mac mini G4-ben a ventilátort a PMU önállóan vezérli, ezért a MorphOS-ben
nincs beépített szenzor ehhez a géphez. A maxtempd ezt pótolja.

| Szenzor | Elhelyezés | Forrás |
|---|---|---|
| remote | Processor | MAX6642 távoli csatorna (CPU dióda) |
| local  | Mainboard | MAX6642 helyi csatorna (az alaplapon) |

## Hogyan működik

- A MAX6642 a PMU I2C buszán van: **1-es busz, 8 bites cím 0x90**
  (device tree: `temp-monitor@190`).
- A maxtempd a MorphOS saját **`pmu.resource`**-án keresztül éri el, ami
  összehangolja a hozzáférést a PMU többi felhasználójával. A hardverhez a
  maxtempd közvetlenül sosem nyúl.
- `INTERVAL` másodpercenként olvassa a chipet, közben az utolsó értéket
  tartja, így a kliensek akármilyen gyakran lekérdezhetik, többletköltség
  nélkül.
- Induláskor ellenőrzi a gyártó ID-t (0x4D). Ha a `pmu.resource` hiányzik,
  ismeretlen verziójú, vagy az ID nem egyezik, kilép.

A `pmu.resource` felülete nem dokumentált, leírása:
[docs/pmu-resource.md](docs/pmu-resource.md) (angolul).

## Miért olvassa ritkábban a valódi szenzort, mint ahogy a kliensek kérik?

A MAX6642 nem a CPU-ra van kötve, hanem a PMU-ra. Ez egy külön
mikrovezérlő, amely a tápellátást, az alvást, az órát és a ventilátort is
kezeli. Minden regiszterolvasás egy kérés a PMU felé egy lassú,
kézfogásos (handshake) soros vonalon, majd az I2C átvitelt maga a PMU
végzi. A MorphOS PMU-rétegében egy regiszter kb. **20 ms**, és ezalatt a
PMU felé vezető vonal foglalt.

Ha a daemon minden kliens-kérésre a chipet olvasná (a screenbar modulok
gyakran 1–2 másodpercenként kérdeznek), az állandó, érezhető terhelést
okozna. A hőmérséklet amúgy is lassan változik, ezért a maxtempd
`INTERVAL` másodpercenként (alapból 30) olvassa a chipet, közben pedig az
utolsó értékkel válaszol. A kliensek akármilyen gyakran kérdezhetnek, a
kijelzett érték legfeljebb intervallumonként egyszer változik.

## Miért melegebb a „Mainboard” szenzor, mint a „Processor”?

Sok tulajdonos azt fogja látni, hogy a local (Mainboard) érték néhány fokkal
a remote (Processor) fölött van, például üresjáratban kb. 53 °C és 49 °C.
Ez ennél a gépnél normális. A valószínű okok:

- **A „local” szenzor maga a MAX6642 chip.** A saját chipjének
  hőmérsékletét méri. Az Open Firmware ezt a csatornát „CPU bottom site”
  néven jelöli, vagyis a chip az alaplapon, a CPU alatt vagy mellett ül,
  más meleg alkatrészek (northbridge, GPU, feszültségszabályzók) között, a
  közvetlen légáramlástól távol. Az alaplap ottani részét méri, nem a CPU-t.
- **A CPU-n van a hűtőborda és a ventilátor.** A remote csatorna a CPU
  lapkájában lévő termikus diódát olvassa (Open Firmware szerint „CPU on
  die”). A hűtés a CPU köré van tervezve, és a PMU úgy szabályozza a
  ventilátort, hogy a CPU tartományon belül maradjon, így az akár
  hűvösebb is lehet, mint a körülötte lévő alaplap.
- **A dióda-mérésnek lehet eltolása (hogy itt mekkora, nem tudni).** A
  távoli dióda mért értéke függ a dióda idealitási tényezőjétől és soros
  ellenállásától. A MAX6642 egy tipikus értékkel számol; ha a CPU diódája
  ettől eltér, a mért érték néhány fokkal eltolódik. Nem ismert, hogy az
  Apple a Mac OS X-ben korrigálta-e ezt. A maxtempd alapból a nyers
  értékeket mutatja; ha tudod, hogy a CPU-d többet vagy kevesebbet mér, a
  `CPUOFFSET=` korrigálja a Processor értékét (lásd Használat).

Ezek magyarázatok, nem az alaplapon végzett mérések: a chip pontos helyét és
az esetleges eltolás nagyságát nem ellenőriztük. Egy másik Mac mini G4-en
(Mac OS X alatt) közzétett terhelési teszt viszont összhangban van velük:
CPU-terhelés alatt mindkét érték emelkedett, az alaplapi jobban, és végig a
CPU-é felett maradt.

## CPU-terhelés

Minden regiszterolvasás egy teljes PMU I2C átvitel, kb. **20 ms**, ami a
MorphOS PMU-rétegében telik el. Egy minta ideje `READS × 20 ms`:

| READS | Regiszter mintánként | Felbontás | Egy minta ideje |
|---|---|---|---|
| 2 | csak a fő bájtok | 1 °C | ~41 ms |
| 4 (alapértelmezett) | fő + kiegészítő bájt | 0,25 °C | ~83 ms |
| 7 | status + fő/kieg./fő újra | 0,25 °C, extra ellenőrzés | ~150 ms |

Az alapbeállítással (`INTERVAL=30 READS=4`) ez kb. 0,3% átlagos terhelés.
A rövid ablakkal átlagoló CPU-kijelzőn 30 másodpercenként egy rövid
tüskeként látszik.

`CPUONLY` esetén a Mainboard csatornát egyáltalán nem olvassa, így egy
mintához feleannyi regiszter kell (az alapértelmezett `READS=4`-nél 4 helyett
2, kb. 41 ms).

## Követelmények

- Mac mini G4 (PowerMac10,1 / 10,2), MorphOS 3.x, `pmu.resource` 50.x
  (a boot image része)
- MorphOS SDK a fordításhoz

## Fordítás

    git clone https://github.com/ProtMonster/morphos-mac-mini-g4-temp-sensor
    cd morphos-mac-mini-g4-temp-sensor
    make

vagy

    gcc -noixemul -O2 -Wall -o maxtempd maxtempd.c

## Használat

    maxtempd [READER=AUTO|NATIVE|CMD] [CMD=<parancs>] [INTERVAL=<másodperc>]
             [READS=2|4|7] [CPUONLY] [CPUOFFSET=<fok>] [VERBOSE]

| Kapcsoló | Alapérték | Jelentés |
|---|---|---|
| `INTERVAL` | 30 | ennyi másodpercenként olvassa a hardvert (legalább 5) |
| `READS` | 4 | regiszterek száma mintánként, lásd a fenti táblázatot |
| `CPUONLY` | ki | csak a Processor (remote) szenzort hozza létre; a Mainboard (local) szenzor nem jön létre, és a regisztereit sem olvassa |
| `CPUOFFSET` | 0 | a Processor értékéhez adott korrekció, -5,0 és +5,0 °C között, legfeljebb két tizedesjeggyel, tizedespont vagy -vessző is jó (pl. `CPUOFFSET=-1.5`); a Mainboard értéket soha nem módosítja |
| `READER` | AUTO | `NATIVE` = pmu.resource, `CMD` = külső parancs, `AUTO` = NATIVE, vagy CMD, ha a NATIVE nem elérhető és meg van adva `CMD=` |
| `CMD` | nincs | opcionális külső olvasó; a kimenetében `reg00: ... [0xhhhh]` (local) és `reg01: ... [0xhhhh]` (remote) sor kell, nyers érték / 256 = °C |
| `VERBOSE` | ki | kiírja az értékeket és hogy mennyi ideig tartott a minta |

A `Version maxtempd` parancs kiírja a telepített verziót, és a daemon
indításkor is kiírja.

Ctrl-C (vagy `Break`) leállítja a daemont és eltávolítja a szenzorokat.

Példa, csak CPU-szenzor, 2 °C-kal kevesebbet mutatva:

    Run >NIL: C:maxtempd CPUONLY CPUOFFSET=-2

A helyes eltolást szoftverből nem lehet megmérni. Ha van mihez, hasonlítsd
össze egy ismert értékkel (pl. ugyanezen a gépen a Mac OS X alatti
CPU-értékkel, vagy a hideg indítás utáni üresjárati értékkel, amikor a CPU
és az alaplap még közel szobahőmérsékletű). A MAX6642 a távoli csatornán
±1 °C pontosságú; ennél nagyobb eltérés a diódából jön, nem a chipből. A
±5 °C-os határ lefedi a reális dióda-eltérést, és kiszűri az elgépelést.

## Telepítés

1. Másold a `maxtempd`-t a `SYS:C/` könyvtárba (vagy bárhová, ami az útvonalon van).
2. Tedd be ezt a sort az `S:user-startup`-ba:

       Run >NIL: C:maxtempd

3. Újraindítás után válaszd ki az új szenzorokat a screenbar modulban, vagy
   nézd meg őket a SensorsList-ben.

Az első olvasást néhányszor újrapróbálja, így a bootolás korai szakaszában is
nyugodtan indítható.

Ha újraindítod a maxtempd-t, a régi szenzorok eltűnnek, és újak jönnek
létre. Elképzelhető, hogy a screenbar modulban újra ki kell választani a
szenzort, vagy újra kell indítani a modult.

## Biztonság és korlátok

- **Csak olvas.** A chipre soha nem ír, csak a 0xFE, 0x00, 0x01, 0x10 és
  0x11 regisztereket olvassa (`READS=7` esetén a 0x02-t is).
- **Csak Mac mini G4-re.** Más gépen ne futtasd: más Mac-eken ugyanazon a
  buszon és címen más eszköz lehet.
- Nem dokumentált MorphOS-felületre épül, egy későbbi MorphOS kiadás
  megváltoztathatja. A maxtempd ellenőrzi a verziót, és ismeretlennel nem
  indul el, de a használat saját felelősségre történik.
- Egy Mac mini G4-en tesztelve.

## Állapot

A projekt „ahogy van” formában érhető el, kiindulópontként mások számára.
Aktív támogatás nincs, és hibajegyeket sem kezelek. Ha nem felel meg az
igényeidnek, nyugodtan forkold és fejleszd tovább.

## Licenc

MIT, lásd [LICENSE](LICENSE).
