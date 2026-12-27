#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Decodificador de la telemetria del firmware OG3D:
  - PGN 0x6A/0xE2 (27362): telemetria general (Parche 8)
  - PGN 0x6A/0xE3 (27363): sensor Hall de altura de cuchilla + limites (Parche 9)

El monitor UDP de AgIO solo muestra el PGN y la IP de origen; este script decodifica
el payload completo segun la tabla de CAMBIOS_PARCHES.md (Parches 8 y 9).

Uso (requiere Python 3, sin dependencias; en Windows: "py" en vez de "python"):

  1) Pegando el hex de una trama (copiado de Packet Sender o Wireshark):
       python decodificar_telemetria.py 80816AE22200640B042C00...
       python decodificar_telemetria.py 80 81 6a e3 0c ...

  2) Escuchando la red en vivo (ejecutalo en un PC de la misma subred; las tramas van
     a broadcast x.x.x.255 asi que llegan a todos). En el PC donde corre AgIO el
     puerto 9999 ya esta ocupado: usa otro equipo, o cambia TELEM_PORT a 9998 en el
     firmware y escucha ese puerto:
       python decodificar_telemetria.py --listen
       python decodificar_telemetria.py --listen 9998

Nota: en vivo descarta silenciosamente el resto de tramas (hello, 0xE1, GNSS...)
y solo decodifica la telemetria 0x6A/0xE2 y el sensor 0x6A/0xE3.
"""
import socket
import struct
import sys

PRE = bytes([0x80, 0x81, 0x6A])           # 0x80 0x81 | src 0x6A
LEN_E2 = 34                                # payload telemetria general
LEN_E3 = 14                                # payload sensor de cuchilla (Parche 9b)

FIX_QUALITY = {0: 'sin fix', 1: 'GPS', 2: 'DGPS', 3: 'PPS', 4: 'RTK Fix',
               5: 'RTK Float', 6: 'estimado', 7: 'manual', 8: 'simulacion'}
FLAGS_E2 = [(0, 'workSwitch=manual/seguro'), (1, 'autoEnable'),
            (2, 'ordenando SUBIR'), (3, 'ordenando BAJAR'),
            (4, 'GNSS fresco'), (5, 'ajustes 0xB8 recibidos')]
FLAGS_E3 = [(0, 'limites ACTIVOS'), (1, 'invertido'),
            (2, 'sensor OK'), (3, 'CORTANDO SUBIDA'),
            (4, 'CORTANDO BAJADA'), (5, 'ADS presente')]
FLAGS2_E3 = [(0, 'FRENANDO SUBIDA'), (1, 'FRENANDO BAJADA')]  # byte 16 (Parche 9b)


def _crc_ok(f, plen):
    crc = sum(f[2:5 + plen]) & 0xFF
    return crc == f[5 + plen], crc


def decodificar_e2(f, src='(hex pegado)'):
    """Decodifica una trama 0x6A/0xE2 de 40 bytes. Devuelve True si era valida."""
    if len(f) < 5 + LEN_E2 + 1:
        print(f'  trama demasiado corta ({len(f)} bytes; se esperaban {5 + LEN_E2 + 1})')
        return False
    if f[4] != LEN_E2:
        print(f'  longitud de payload inesperada: {f[4]} (se esperaba {LEN_E2})')
        return False
    ok, crc = _crc_ok(f, LEN_E2)
    if not ok:
        print(f'  CRC INCORRECTO: calculado 0x{crc:02X}, recibido 0x{f[5 + LEN_E2]:02X}')
        return False

    fixq, sats, fixt, flags = f[5], f[6], f[7], f[8]
    hdop, speed, gga_age, watchdog = struct.unpack_from('<HHHH', f, 9)
    alt, target = struct.unpack_from('<ii', f, 17)
    cut, pwm = struct.unpack_from('<Hh', f, 25)
    baud, uptime = struct.unpack_from('<II', f, 29)
    version, reservado = f[37], f[38]

    fl = ', '.join(n for b, n in FLAGS_E2 if flags & (1 << b)) or 'ninguno'
    fresco = 'FRESCA' if flags & (1 << 4) else 'OBSOLETA -> FAILSAFE NEUTRO (Parche 1)'
    alt_s = 'SIN ALTURA (centinela)' if alt >= 22000000 else f'{alt / 1000:.3f} m'
    tgt_s = 'SIN OBJETIVO (manual)' if target >= 20000000 else f'{target / 1000:.3f} m'
    spd_s = 'invalida' if speed >= 32000 else f'{speed / 100:.2f} km/h'
    h = uptime // 3600
    mnt = (uptime % 3600) // 60

    print(f'PGN 0x6A/0xE2 (27362)  IP {src}  CRC OK  (formato v{version})')
    print(f'  GNSS : calidad {fixq} ({FIX_QUALITY.get(fixq, "?")}), {sats} sats, tipo {fixt}, HDOP {hdop / 100:.2f}')
    print(f'  GGA  : edad {gga_age} ms ({fresco}) | watchdog {watchdog} | GPS {baud} baudios')
    print(f'  ALT  : {alt_s} | objetivo: {tgt_s} | velocidad {spd_s}')
    print(f'  CUCHA: cutValve {cut} (100=neutro) | PWM {pwm} (+subir/-bajar)')
    print(f'  FLAGS: 0b{flags:08b} -> {fl} | uptime {uptime} s ({h}h{mnt:02d}m)')
    print(f'  HEX  : {f.hex(" ")}')
    return True


def decodificar_e3(f, src='(hex pegado)'):
    """Decodifica una trama 0x6A/0xE3 de 20 bytes (sensor Hall + limites + frenado)."""
    if len(f) < 5 + LEN_E3 + 1:
        print(f'  trama demasiado corta ({len(f)} bytes; se esperaban {5 + LEN_E3 + 1})')
        return False
    if f[4] != LEN_E3:
        print(f'  longitud de payload inesperada: {f[4]} (se esperaba {LEN_E3})')
        return False
    ok, crc = _crc_ok(f, LEN_E3)
    if not ok:
        print(f'  CRC INCORRECTO: calculado 0x{crc:02X}, recibido 0x{f[5 + LEN_E3]:02X}')
        return False

    raw, filt, lim_top, lim_bot = struct.unpack_from('<HHHH', f, 5)
    flags, margen, pct, flags2 = f[13], f[14], f[15], f[16]
    frenado = struct.unpack_from('<H', f, 17)[0]

    fl = ', '.join(n for b, n in FLAGS_E3 if flags & (1 << b)) or 'ninguno'
    fl2 = ', '.join(n for b, n in FLAGS2_E3 if flags2 & (1 << b)) or 'sin freno activo'
    lim_s = 'sin capturar' if (lim_top <= 0 and lim_bot <= 0) else f'tope {lim_top} / fondo {lim_bot}'
    pct_s = f'{pct} %' if pct <= 100 else 'N/A (limites sin capturar)'

    print(f'PGN 0x6A/0xE3 (27363)  IP {src}  CRC OK  (sensor Hall de cuchilla, Parche 9)')
    print(f'  SENSOR: cruda {raw} | filtrada {filt} | '
          f'voltaje aprox {(raw * 0.0001875):.3f} V (PGA +-6.144 V)')
    print(f'  LIMITES: {lim_s} | margen de parada {margen} cuentas')
    print(f'  POSICION entre limites: {pct_s}')
    print(f'  FLAGS: 0b{flags:08b} -> {fl}')
    print(f'  FRENADO progresivo: zona {frenado} cuentas | FLAGS2: 0b{flags2:08b} -> {fl2}')
    print(f'  HEX  : {f.hex(" ")}')
    return True


def extraer_trama(datagrama):
    """Busca 0x80 0x81 0x6A 0xE2/0xE3 dentro de un datagrama (por si va concatenado)."""
    for pgn, plen, dec in ((0xE2, LEN_E2, 'e2'), (0xE3, LEN_E3, 'e3')):
        magic = PRE + bytes([pgn])
        i = datagrama.find(magic)
        if i >= 0:
            return dec, datagrama[i:i + 5 + plen + 1]
    return None, None


def modo_hex(args):
    hexs = ''.join(a for a in args if a not in ('-', '--')).replace(' ', '').replace(':', ',').replace(',', '')
    try:
        raw = bytes.fromhex(hexs)
    except ValueError:
        print('Hex no valido. Ejemplo: py decodificar_telemetria.py 80816AE222...')
        return 1
    print(f'Trama pegada: {len(raw)} bytes')
    dec, frame = extraer_trama(raw)
    if dec == 'e2':
        return 0 if decodificar_e2(frame) else 1
    if dec == 'e3':
        return 0 if decodificar_e3(frame) else 1
    print('  cabecera no es 0x80 0x81 0x6A 0xE2 ni ...0xE3')
    return 1


def modo_listen(puerto):
    sk = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sk.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        sk.bind(('', puerto))
    except OSError as e:
        print(f'No se pudo abrir el puerto UDP {puerto}: {e}')
        print('Si AgIO corre en este PC, usa otro equipo o cambia TELEM_PORT en el firmware (p.ej. 9998).')
        return 1
    print(f'Escuchando telemetria 0x6A/0xE2 y sensor 0x6A/0xE3 en UDP {puerto}... (Ctrl+C para salir)')
    print('(las tramas de otros PGNs se ignoran)\n')
    try:
        while True:
            data, addr = sk.recvfrom(2048)
            dec, frame = extraer_trama(data)
            if dec == 'e2':
                decodificar_e2(frame, src=addr[0])
            elif dec == 'e3':
                decodificar_e3(frame, src=addr[0])
    except KeyboardInterrupt:
        print('\nSaliendo.')
    finally:
        sk.close()
    return 0


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 1
    if args[0] == '--listen':
        return modo_listen(int(args[1]) if len(args) > 1 else 9999)
    return modo_hex(args)


if __name__ == '__main__':
    sys.exit(main())
