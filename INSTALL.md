# Installationsanleitung (für Anfänger) — NBT EVO Android Auto

Diese Anleitung erklärt **Schritt für Schritt** und ohne Vorkenntnisse, wie du das Projekt baust, testest und auf deinem eigenen BMW NBT EVO installierst. Wenn ein Begriff unklar ist, schau unten ins [Glossar](#glossar).

> ⚠️ **Wichtig vorab**
> * Nur an **deinem eigenen Auto** (oder mit ausdrücklicher Erlaubnis) verwenden.
> * Es werden **keine** Original-Dateien des Autos verändert oder gelöscht – alles landet als neue Dateien in einem eigenen Ordner. Trotzdem: **vorher lesen**, in Ruhe machen, nicht während der Fahrt.
> * **Wireless Android Auto funktioniert noch nicht** (siehe [README](README.md#wireless-android-auto)). Aktuell geht nur **Kabel (USB)**.
> * Der QNX-Build und der Einbau im Auto wurden **noch nicht getestet** – das Projekt ist ein Port, der auf dem PC nachweislich läuft, aber am Fahrzeug noch bestätigt werden muss. Du bist hier Pionier.

---

## 1. Was ist das überhaupt?

Ein Plugin für das BMW-Infotainment (Head Unit **NBT EVO** mit ID5/ID6), das **Android Auto** auf dem Bildschirm anzeigt. Das Handy wird per USB angeschlossen, das Auto zeigt Android Auto an und leitet Bedienung (iDrive) und Ton weiter.

**Was du brauchst (Checkliste):**

| Brauchst du | Wofür | Woher |
|---|---|---|
| Einen Linux-PC (Ubuntu/Debian o. ä.) | Bauen und Testen | — |
| `git`, `python3`, `gcc`, `g++` | Programm herunterladen und bauen | Paketverwaltung: `sudo apt install git python3 build-essential` |
| **QNX SDP 6.5.0** (nur für den Auto-Build) | Damit die Programme fürs Auto (ARM/QNX) übersetzt werden | BlackBerry QNX (kostenloser Download nach Registrierung) |
| Ein **Android-Auto-Zertifikat** (`hu.crt` + `hu.key`) | Das Handy prüft damit, ob das Auto vertrauenswürdig ist | Nicht im Projekt enthalten – siehe [Schritt 4](#4-zertifikat-besorgen) |
| Dein Auto mit **OPT_DEBUG-SSH** (IP-Adresse) | Um die Dateien aufs Auto zu kopieren | Siehe unten |
| USB-Kabel + Android-Handy mit Android Auto | Zum Testen | — |

**Was du NICHT brauchst:** BMW-Firmware, PSdZData, spezielle Kabel oder einen Laptop im Auto.

---

## 2. Projekt herunterladen

Öffne ein Terminal (Programm „Terminal“) und tippe:

```bash
git clone --recursive https://github.com/exceptioN3/nbt-evo-androidauto.git
cd nbt-evo-androidauto
```

Das `--recursive` ist wichtig: Es lädt auch die beiden Unterprojekte (`bmw-cic-mmi` mit mbedTLS und `nbt-evo-toolkit`) mit herunter.

**Häufiger Fehler:** Wenn du vergessen hast, `--recursive` zu schreiben, kommt später „mbedTLS 3.6.7 not found“. Dann einfach nachholen:

```bash
git submodule update --init --recursive
```

---

## 3. Zuerst am PC testen (ohne Auto, ohne QNX)

Das geht immer und zeigt dir, ob alles korrekt gebaut und getestet wird:

```bash
python3 tools/build.py --target host
```

Am Ende muss stehen:

```
PASS: test_aa_protocol
PASS: test_display_pipeline
PASS: test_plugin_host
```

Wenn das so aussieht, ist der Code in Ordnung. Das dauert beim ersten Mal 1–2 Minuten (mbedTLS wird kompiliert), danach ist es schneller.

---

## 4. Zertifikat besorgen

Das Handy lehnt die Verbindung ab, wenn kein gültiges Head-Unit-Zertifikat vorhanden ist. Das Projekt darf es aus Lizenzgründen nicht mitliefern.

Lege einen Ordner an, z. B.:

```bash
mkdir -p ~/aa-certs
```

Dort müssen **genau zwei Dateien** liegen:

```
~/aa-certs/hu.crt   (Zertifikat, PEM-Format, beginnt mit -----BEGIN CERTIFICATE-----)
~/aa-certs/hu.key   (privater Schlüssel, PEM-Format, beginnt mit -----BEGIN ... PRIVATE KEY-----)
```

**Woher?**
* Du hast bereits ein eigenes AA-Head-Unit-Zertifikat → einfach hineinkopieren und umbenennen.
* Du hast keins → das Upstream-Projekt `bmw-cic-mmi` hat im Unterordner `bmw-cic-mmi/aa/certs/` Beispielzertifikate (`AAHU.CRT`, `AAHU.KEY`). Zum Ausprobieren kannst du sie kopieren:

  ```bash
  cp bmw-cic-mmi/aa/certs/AAHU.CRT ~/aa-certs/hu.crt
  cp bmw-cic-mmi/aa/certs/AAHU.KEY ~/aa-certs/hu.key
  chmod 600 ~/aa-certs/hu.key
  ```

  (Nur für den eigenen Testgebrauch – das sind fremde Zertifikate.)

---

## 5. Für das Auto bauen (QNX SDP 6.5.0)

Ohne QNX SDP 6.5.0 geht dieser Schritt nicht. Nach der Installation von QNX SDP hast du irgendwo eine Datei `qnxsdp-env.sh`. Im Terminal:

```bash
source /pfad/zu/qnx650/qnxsdp-env.sh
python3 tools/build.py --target qnx
```

Wenn alles klappt, entstehen zwei Pakete:

```
out/qnx/nbtevo-aa-stage0.tar   ← Test-Plugin (beweist nur, dass das Auto es lädt)
out/qnx/nbtevo-aa-full.tar     ← das eigentliche Android Auto
```

**Hinweis:** Der QNX-Build wurde vom Entwickler noch nie ausgeführt. Falls Fehler kommen, ist das erwartbar – dann bitte die Fehlermeldung notieren. Mit `NBTEVO_CARVE=/pfad/zu/deinem/carve/opt/hmi/ID5/lib` kannst du echte BMW-Bibliotheken einbinden; ohne diese Angabe werden Platzhalter-Bibliotheken erzeugt (nur zum Linken).

---

## 6. Auto vorbereiten: IP-Adresse herausfinden

Dein Auto muss im Netzwerk erreichbar sein und SSH (Benutzer `root`) erlauben („OPT_DEBUG“). Die IP-Adresse findest du z. B. im Router (Fritzbox → Geräte) oder mit:

```bash
ip neigh | grep -i 192.168
```

**Verbindung testen** (du wirst nach einem Passwort gefragt oder kommst direkt rein):

```bash
ssh -o HostKeyAlgorithms=+ssh-rsa root@<AUTO-IP>
```

Wenn das klappt, tippe `exit` zum Beenden.

---

## 7. Auto auslesen (nur lesen, ändert nichts)

```bash
./scripts/probe_hu.sh <AUTO-IP>
```

Das erzeugt eine Datei `hu_probe_....txt`. Darin steht, welche USB-Pfade, Bildschirm-Layer und Audio-Geräte dein Auto hat. Gut aufheben – wichtig, falls etwas nicht klappt.

---

## 8. Stage 0: Beweisen, dass das Plugin geladen wird

```bash
./scripts/deploy_ssh.sh <AUTO-IP> stage0
```

Das kopiert das Test-Plugin aufs Auto und startet die Oberfläche neu. **Ca. 30 Sekunden warten**, dann prüfen:

```bash
ssh -o HostKeyAlgorithms=+ssh-rsa root@<AUTO-IP> \
  'ls -l /tmp/aaplugin_loaded /tmp/aaplugin_created'
```

Wenn beide Dateien existieren, war Stage 0 erfolgreich. Wenn nicht: [Fehlerbehebung](#fehlerbehebung).

---

## 9. Stage 1: Android Auto installieren

```bash
./scripts/deploy_ssh.sh <AUTO-IP> full ~/aa-certs
```

Das kopiert das volle Programm und dein Zertifikat (`hu.crt`/`hu.key` landen unter `/var/nbtevo_aa/`). Das Auto startet die Oberfläche neu. Warte wieder ~30 Sekunden.

**So benutzt du es im Auto:**
1. Im iDrive-Menü **Multimedia → Android Auto** öffnen.
2. Handy per USB anschließen (das Handy muss Android Auto installiert/aktiviert haben).
3. Nach ein paar Sekunden erscheint Android Auto auf dem Bildschirm.

**Tipp:** Falls der Bildschirm schwarz bleibt, probiere die Datei `/var/nbtevo_aa/decoder.txt` mit Inhalt `null` (Testbild) oder `openh264` – siehe [README](README.md#optional-runtime-config-varnbtevo_aa).

---

## 10. Alles rückgängig machen (Rollback)

Ein Befehl, jederzeit:

```bash
./scripts/rollback_ssh.sh <AUTO-IP>
```

Das verschiebt den Plugin-Ordner aus dem aktiven Pfad und startet die Oberfläche neu – das Auto ist danach wieder wie vorher.

---

## Fehlerbehebung

| Problem / Meldung | Ursache | Lösung |
|---|---|---|
| `mbedTLS 3.6.7 not found` | Unterprojekte fehlen | `git submodule update --init --recursive` |
| `QNX SDP 6.5.0 not configured` | QNX-Umgebung nicht geladen | `source /pfad/zu/qnx650/qnxsdp-env.sh` |
| `ntoarm-gcc not found` | Falsche QNX-Version / Pfad | Prüfen, ob QNX SDP 6.5.0 installiert ist |
| `hu.crt/hu.key missing` | Zertifikat fehlt am Auto | `./scripts/deploy_ssh.sh <IP> full ~/aa-certs` |
| `Permission denied (publickey)` / SSH geht nicht | SSH am Auto nicht aktiviert | OPT_DEBUG am Auto aktivieren, IP prüfen |
| `Connection timed out` | Falsche IP / anderes Netz | IP im Router prüfen, gleiches WLAN |
| Stage 0: `/tmp/aaplugin_loaded` fehlt | Plugin wurde nicht geladen | Probe-Datei ansehen; Logs: `ssh root@<IP> 'sloginfo \| grep -i aa'` |
| Bildschirm schwarz | Decoder-Problem | `/var/nbtevo_aa/decoder.txt` → `null` (Testbild) oder `openh264` |
| Handy verbindet nicht | Zertifikat ungültig oder Kabel | Anderes Kabel probieren; Zertifikat prüfen |
| Kein Ton | Audio-Konfiguration | Standard ist Bluetooth-Audio (im Auto mit Handy koppeln); sonst `audio.txt` |
| Wireless geht nicht | Noch nicht implementiert | Aktuell nur USB-Kabel; Details im README |

Logs ansehen:

```bash
ssh -o HostKeyAlgorithms=+ssh-rsa root@<AUTO-IP> 'sloginfo | grep -i aa'
```

---

## Glossar

* **Head Unit (HU)** – das Autoradio/Infotainment-Steuergerät im Auto (hier: BMW NBT EVO).
* **SSH** – verschlüsselte Fernsteuerung per Terminal; damit kopierst du Dateien aufs Auto.
* **IP-Adresse** – die „Hausnummer“ des Autos im Netzwerk (z. B. `192.168.1.50`).
* **QNX SDP** – die Programmierumgebung für das Betriebssystem QNX, das im Auto läuft. Man braucht sie, um die Programme fürs Auto zu übersetzen.
* **Cross-Build** – am Linux-PC Programme für ein anderes Gerät (ARM/QNX) bauen.
* **mbedTLS** – Krypto-Bibliothek für die verschlüsselte Verbindung zum Handy.
* **Stage 0 / Stage 1** – erst ein minimales Test-Plugin (beweist, dass das Auto es lädt), dann das volle Programm.
* **Rollback** – alles wieder auf den Ausgangszustand zurücksetzen.
* **Tarball** – eine `.tar`-Datei (wie eine ZIP-Datei), hier das fertige Installationspaket.
