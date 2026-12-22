#!/usr/bin/env python3
"""Invia nome e password di una rete Wi-Fi a Sparky attraverso il cavo USB.

I dati vanno solo alla scheda: non vengono stampati ne' salvati sul Mac.
"""
import getpass, glob, os, re, select, sys, termios, time, tty


def righe(fd, secondi):
    """Legge le righe della scheda finche' scade il tempo."""
    fine, resto = time.time() + secondi, b""
    while time.time() < fine:
        if select.select([fd], [], [], 0.2)[0]:
            resto += os.read(fd, 4096)
            *complete, resto = resto.split(b"\n")
            for r in complete:
                yield r.decode(errors="replace").strip()


def collega(nome, password):
    porte = glob.glob("/dev/cu.usbserial*") + glob.glob("/dev/cu.wchusbserial*")
    if not porte:
        sys.exit("Non trovo la scheda: collegala al Mac con il cavo USB.")
    fd = os.open(porte[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        tty.setraw(fd)
        a = termios.tcgetattr(fd)
        a[2] = (a[2] | termios.CLOCAL | termios.CREAD) & ~termios.HUPCL
        a[4] = a[5] = termios.B115200
        termios.tcsetattr(fd, termios.TCSANOW, a)
        print("Aspetto che Sparky sia pronto...")
        for r in righe(fd, 9):
            if "Sparky 2.0!" in r or r.startswith("fps"):
                break
        else:
            sys.exit("La scheda non risponde. Stacca e riattacca il cavo, poi riprova.")
        time.sleep(1)
        os.write(fd, b"c" + nome.encode() + b"\n" + password.encode() + b"\n")
        ricevuto, tentativi = False, 0
        for r in righe(fd, 130):
            if "ricevuti:" in r:
                ricevuto = True
                print("Dati ricevuti. Provo a collegarmi (fino a 2 minuti)...")
            elif not ricevuto:
                continue
            elif "dati non validi" in r:
                sys.exit("Nome o password non validi.")
            elif r.startswith("online:"):
                print("\nCOLLEGATO! Apri http://" + r.split()[1])
                return True
            elif "associato" in r:
                print("  rete agganciata, chiedo l'indirizzo...")
            elif m := re.search(r"collegamento non riuscito: (.*), segnale (-?\d+) dBm", r):
                tentativi += 1
                visto = f"segnale {m[2]} dBm" if m[2] != "0" else "la scheda NON vede questa rete"
                print(f"  tentativo {tentativi}: {m[1]}, {visto}")
                if tentativi == 2:
                    break
        print("\nNon collegato." if ricevuto else "\nLa scheda non ha ricevuto i dati: riprova.")
        return False
    finally:
        os.close(fd)


if __name__ == "__main__":
    print("Accendi l'hotspot e tieni il telefono a 10-20 cm dalla scheda.\n")
    nome = input("Nome della rete: ")
    password = getpass.getpass("Password (non si vede mentre scrivi): ")
    if not 1 <= len(nome.encode()) <= 32:
        sys.exit("Il nome deve avere da 1 a 32 caratteri.")
    if password and not 8 <= len(password.encode()) <= 63:
        sys.exit("La password deve avere da 8 a 63 caratteri.")
    collega(nome, password)
