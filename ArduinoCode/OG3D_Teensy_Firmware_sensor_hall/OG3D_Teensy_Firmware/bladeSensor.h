//--------------------------------------------------------------------------------
// bladeSensor.h -- Parche 9: sensor Hall de altura de cuchilla + limites de carrera
//
// QUE HACE:
//   Lee por I2C el canal AIN2 del ADS1115 U20 de la AiO v4.5 (el que el esquema
//   deja libre: AIN2/AIN3 sin conectar, direccion 0x48, ADDR a GND). Ahi se
//   conecta un sensor Hall de altura ratiometrico (p. ej. GM 23405178 del Camaro:
//   5 V, salida 0.5-4.5 V proporcional a la posicion del iman).
//   Con esa lectura el firmware corta la valvula ANTES de que el pistón llegue al
//   final de carrera fisico, tanto en modo manual (palanca) como en automatico,
//   y en la zona previa al tope reduce la orden de forma progresiva (Parche 9b)
//   para llegar despacio en vez de estampar la cuchilla contra el corte.
//   Los limites NO se programan en el codigo: se capturan desde la pestaña
//   "Cuchilla" de la configuracion de OpenGrade3D (PGN 0x61/0xB9) y se guardan
//   en la EEPROM del Teensy. El sensor y su estado se publican en la trama
//   0x6A/0xE3 (14 bytes de payload) que AgIO reenvia a la app.
//
// POR QUE PGA ±6.144 V Y SIN DIVISOR:
//   En modo single-ended el ADS1115 solo puede convertir hasta VDD+0.3 V (5.3 V),
//   y con el PGA por defecto (±4.096 V) las lecturas por encima de 4.096 V
//   saturarian: se perderia el final de la carrera del sensor (hasta 4.5 V).
//   Con PGA ±6.144 V todo el rango 0-4.5 V entra dentro de la escala y cada
//   cuenta son 187.5 uV (~21300 cuentas para el recorrido util del sensor).
//
// SEGURIDAD / FALLOS:
//   - Sin sensor detectado o con bus I2C caido (bsAlive=false) los limites se
//     ignoran y el modulo se comporta exactamente como el firmware original.
//   - El corte de limite SOLO pone pwmValue a 0 (valvula en neutro, cerrojo
//     liberado); nunca invierte el sentido por su cuenta. En la zona de frenado
//     la orden se escala hacia abajo sin llegar a cerrar la valvula (minimo de
//     valvula garantizado) hasta que se pisa el margen de parada.
//   - Configuracion sin capturar o con capturas practicamente iguales: limites
//     desactivados automaticamente.
//--------------------------------------------------------------------------------
#ifndef BLADE_SENSOR_H
#define BLADE_SENSOR_H

#include <Arduino.h>
#include <Wire.h>
#include <EEPROM.h>

// Necesita que ya se haya incluido OG3D_Globals.h (define Udp e ipDestination).
extern EthernetUDP Udp;
extern uint8_t ipDestination[];
// Minimos de valvula definidos en el sketch principal (se declaran mas abajo,
// despues de este include; con extern basta para usarlos aqui dentro).
extern int32_t pwmMinUp;
extern int32_t pwmMinDw;

//---------------- Ajustes de hardware (AiO v4.5) ----------------
#define BS_ADS_ADDR_A 0x48  // ADS1115 U20 del circuito WAS (pin ADDR a GND)
#define BS_ADS_ADDR_B 0x49  // segunda ADS de la AiO (por si esta montada): mismo canal AIN2
#define BS_ADS_REG_CONV 0x00
#define BS_ADS_REG_CONF 0x01
// Config: OS=1 | MUX=110 (AIN2 vs GND) | PGA=000 (±6.144 V) | MODE=0 (continuo)
//         | DR=100 (128 SPS) | comparador desactivado (COMP_QUE=11)
#define BS_ADS_CONF 0xE083

//---------------- Estado del sensor ----------------
static uint8_t bsAddr = 0;           // direccion I2C donde se encontro el ADS
static bool bsAdsFound = false;      // ADS detectado en el bus
static bool bsAlive = false;         // la ultima lectura I2C fue correcta
static bool bsHasValue = false;      // ya hay al menos una lectura para el filtro
static uint16_t bsRaw = 0;           // ultima lectura cruda (0..32767)
static int32_t bsFiltered = 0;       // lectura filtrada (EMA 1/2, ~50 ms por paso)
static uint32_t bsLastReadMs = 0;
static uint32_t bsLastProbeMs = 0;
static uint32_t bsLastTelemMs = 0;

//---------------- Configuracion de limites (EEPROM, editable desde la app) ----------------
static bool bsEnabled = false;       // limites de carrera activos
static bool bsInvert = false;        // marcar si el sensor sube de lectura al BAJAR la cuchilla
static int32_t bsLimitTop = 0;       // lectura capturada con la cuchilla ARRIBA del todo
static int32_t bsLimitBottom = 0;    // lectura capturada con la cuchilla ABAJO del todo
static int32_t bsMargin = 200;       // margen de parada en cuentas ADS antes del tope
static int32_t bsBrake = 400;        // Parche 9b: zona de frenado progresivo en cuentas antes del margen (0 = sin freno)
static bool bsStopHigh = false;      // este ciclo se corto una orden de SUBIR por limite
static bool bsStopLow = false;       // este ciclo se corto una orden de BAJAR por limite
static bool bsBrakeHigh = false;     // este ciclo la orden de SUBIR quedo escalada por la zona de frenado
static bool bsBrakeLow = false;      // este ciclo la orden de BAJAR quedo escalada por la zona de frenado

// Bloque EEPROM propio (los ajustes de valvula usan 2..32 y la red el 60..63)
#define BS_EEP_IDENT_ADDR 100
#define BS_EEP_IDENT_VAL 0x5B
#define BS_EEP_DATA_ADDR 101  // enabled, invert, top(2), bottom(2), margin(2), brake(2)

struct BsEeprom {
	uint8_t enabled;
	uint8_t invert;
	int16_t top;
	int16_t bottom;
	uint16_t margin;
	uint16_t brake;  // Parche 9b: bloque viejo sin este campo -> 0xFFFF -> valor por defecto
};

// Trama 0x6A/0xE3: lectura del sensor hacia la app (payload de 14 bytes)
static uint8_t BS3[] = { 0x80, 0x81, 0x6a, 0xe3, 14,
	0, 0,   //  5.. 6: lectura cruda (u16)
	0, 0,   //  7.. 8: lectura filtrada (u16)
	0, 0,   //  9..10: limite superior capturado (u16)
	0, 0,   // 11..12: limite inferior capturado (u16)
	0,      // 13: flags (b0 activo, b1 invertido, b2 sensor OK, b3 corto SUBIR, b4 corto BAJAR, b5 ADS presente)
	0,      // 14: margen de parada (0..250)
	0,      // 15: posicion entre limites en % (0..100, 255 = limites invalidos)
	0,      // 16: flags2 (b0 frenando SUBIR, b1 frenando BAJADA)
	0, 0,   // 17..18: zona de frenado progresivo (u16, 0..1000 cuentas)
	0xCC }; // 19: CRC

//------------------------------------------------------------------------------
// Busca el ADS en 0x48 y luego 0x49; si lo encuentra lo deja en conversion
// continua de AIN2. Reintenta solo cada 1 s si no hay ADS (bsAdsFound=false).
//------------------------------------------------------------------------------
static void bladeSensorSetup() {
	bsLastProbeMs = millis();
	Wire.begin();

	const uint8_t candidatos[2] = { BS_ADS_ADDR_A, BS_ADS_ADDR_B };
	bsAdsFound = false;
	for (int i = 0; i < 2 && !bsAdsFound; i++) {
		Wire.beginTransmission(candidatos[i]);
		if (Wire.endTransmission() == 0) {
			bsAddr = candidatos[i];
			bsAdsFound = true;
		}
	}
	if (!bsAdsFound) {
		bsAlive = false;
		return;
	}

	Wire.beginTransmission(bsAddr);
	Wire.write(BS_ADS_REG_CONF);
	Wire.write((uint8_t)(BS_ADS_CONF >> 8));
	Wire.write((uint8_t)(BS_ADS_CONF & 0xFF));
	if (Wire.endTransmission() != 0) {
		bsAdsFound = false;
		bsAlive = false;
		return;
	}
	bsAlive = false;
	bsHasValue = false;
}

//------------------------------------------------------------------------------
// Lee el registro de conversion (autotemporizado, cada 50 ms). Se llama desde
// loop() fuera del bloque de 200 Hz para no depender del flujo GNSS/0xBA.
//------------------------------------------------------------------------------
static void bladeSensorTask() {
	uint32_t now = millis();

	if (!bsAdsFound) {
		if (now - bsLastProbeMs >= 1000) bladeSensorSetup();
		return;
	}
	if (now - bsLastReadMs < 50) return;
	bsLastReadMs = now;

	Wire.beginTransmission(bsAddr);
	Wire.write(BS_ADS_REG_CONV);
	if (Wire.endTransmission() != 0) {
		bsAlive = false;
		return;
	}
	if (Wire.requestFrom((int)bsAddr, (int)2) != 2) {
		bsAlive = false;
		return;
	}
	uint16_t v = ((uint16_t)Wire.read() << 8) | (uint16_t)Wire.read();
	bsAlive = true;
	bsRaw = v;
	if (!bsHasValue) {
		bsFiltered = (int32_t)v;  // primera lectura: arranca sin rampa
		bsHasValue = true;
	} else {
		bsFiltered = (bsFiltered + (int32_t)v) >> 1;  // EMA 1/2
	}
}

//------------------------------------------------------------------------------
// Parche 9: nucleo de seguridad. Corta la orden de movimiento (pwmValue=0,
// valvula en neutro) si la cuchilla ya esta en el tope capturado del lado hacia
// el que se esta mandando, y en la zona previa al tope (Parche 9b) escala la
// orden de forma progresiva para llegar despacio en vez de estamparla.
// Depende de bsInvert:
//   invert=false: la lectura SUBE cuando la cuchilla SUBE (montaje normal)
//   invert=true : la lectura BAJA cuando la cuchilla SUBE (montaje girado)
//------------------------------------------------------------------------------
static void bladeLimitStop(int32_t &pwmValue) {
	bsStopHigh = false;
	bsStopLow = false;
	bsBrakeHigh = false;
	bsBrakeLow = false;

	if (!bsEnabled || !bsAlive || !bsAdsFound) return;
	if (bsLimitTop <= 0 || bsLimitBottom <= 0) return;

	int32_t hi = (bsLimitTop > bsLimitBottom) ? bsLimitTop : bsLimitBottom;
	int32_t lo = (bsLimitTop > bsLimitBottom) ? bsLimitBottom : bsLimitTop;
	if (hi - lo < 300) return;  // capturas practicamente iguales: no es fiable

	bool up = pwmValue > 0;  // mandando SUBIR (false = mandando BAJAR la cuchilla)
	int32_t stopPt;          // lectura en la que esta el punto de corte duro
	bool readingRises;       // la lectura crece al acercarse a ese tope
	if (up) {
		stopPt = bsInvert ? (lo + bsMargin) : (hi - bsMargin);
		readingRises = !bsInvert;
	} else {
		stopPt = bsInvert ? (hi - bsMargin) : (lo + bsMargin);
		readingRises = bsInvert;
	}

	// Cuentas que faltan hasta el punto de corte en el sentido de la orden.
	// Solo se actua en el sentido HACIA el tope: alejarse del limite nunca
	// se corta ni se frena, para que la cuchilla no se quede pegada.
	int32_t toGo = readingRises ? (stopPt - bsFiltered) : (bsFiltered - stopPt);
	if (toGo <= 0) {  // en el tope (o pasado): valvula a neutro, auto sigue enganchado
		pwmValue = 0;
		if (up) bsStopHigh = true;
		else bsStopLow = true;
		return;
	}

	// Parche 9b: frenado progresivo. Dentro de la zona de frenado la orden se
	// escala linealmente (plena al entrar en la zona, pwmMin justo antes del
	// punto de corte) para llegar despacio. No se baja del minimo de valvula
	// para no cerrarla antes de tiempo: el corte a 0 sigue siendo el de arriba,
	// al pisar el margen de parada.
	if (bsBrake > 0 && toGo < bsBrake) {
		int32_t minPwm = up ? pwmMinUp : pwmMinDw;
		int32_t scaled = (pwmValue * toGo) / bsBrake;
		if (scaled > 0 && scaled < minPwm) scaled = minPwm;
		pwmValue = scaled;
		if (up) bsBrakeHigh = true;
		else bsBrakeLow = true;
	}
}

//------------------------------------------------------------------------------
// Guarda/lee el bloque de EEPROM del sensor.
//------------------------------------------------------------------------------
static void bladeSensorSaveEEPROM() {
	BsEeprom b;
	b.enabled = bsEnabled ? 1 : 0;
	b.invert = bsInvert ? 1 : 0;
	b.top = (int16_t)constrain(bsLimitTop, 0, 32767);
	b.bottom = (int16_t)constrain(bsLimitBottom, 0, 32767);
	b.margin = (uint16_t)constrain(bsMargin, 0, 250);
	b.brake = (uint16_t)constrain(bsBrake, 0, 1000);
	EEPROM.update(BS_EEP_IDENT_ADDR, BS_EEP_IDENT_VAL);
	EEPROM.put(BS_EEP_DATA_ADDR, b);
}

static void bladeSensorReadEEPROM() {
	if (EEPROM.read(BS_EEP_IDENT_ADDR) != BS_EEP_IDENT_VAL) return;
	BsEeprom b;
	EEPROM.get(BS_EEP_DATA_ADDR, b);
	if (b.enabled > 1 || b.invert > 1 || b.margin > 250) return;  // bloque corrupto
	bsEnabled = (b.enabled != 0);
	bsInvert = (b.invert != 0);
	bsLimitTop = b.top;
	bsLimitBottom = b.bottom;
	bsMargin = b.margin;
	// Bloque guardado por una version sin frenado: brake no existia y leo 0xFFFF
	bsBrake = (b.brake > 1000) ? 400 : b.brake;
	// Capturas sin sentido: limites desactivados hasta recalibrar desde la app
	if (bsLimitTop <= 0 || bsLimitBottom <= 0 || abs(bsLimitTop - bsLimitBottom) < 300) {
		bsEnabled = false;
	}
}

//------------------------------------------------------------------------------
// Recibe el payload (12 bytes) del PGN 0x61/0xB9 que envia la pestaña "Cuchilla"
// de la app. d apunta a udpData[5]. Guarda en EEPROM como los ajustes 0xB8.
//   [0] activar limites | [1] invertir | [2..3] tope superior | [4..5] tope inferior
//   [6] margen de parada | [7..8] zona de frenado progresivo (u16) | [9..11] reservados
//------------------------------------------------------------------------------
static void bladeSensorSetFromPgn(const byte *d) {
	bsEnabled = (d[0] != 0);
	bsInvert = (d[1] != 0);
	bsLimitTop = (int32_t)((uint16_t)d[2] | ((uint16_t)d[3] << 8));
	bsLimitBottom = (int32_t)((uint16_t)d[4] | ((uint16_t)d[5] << 8));
	bsMargin = (int32_t)d[6];
	if (bsMargin > 250) bsMargin = 250;
	bsBrake = (int32_t)((uint16_t)d[7] | ((uint16_t)d[8] << 8));
	if (bsBrake > 1000) bsBrake = 1000;
	if (bsLimitTop > 32767 || bsLimitBottom > 32767 || bsLimitTop <= 0 || bsLimitBottom <= 0
	    || abs(bsLimitTop - bsLimitBottom) < 300) {
		bsEnabled = false;  // captura invalida: no aplicar
	}
	bladeSensorSaveEEPROM();
}

//------------------------------------------------------------------------------
// Publica el estado del sensor (0x6A/0xE3) cada 100 ms hacia ipDestination:9999;
// AgIO lo reenvia al bucle de la app igual que la telemetria 0xE2 (Parche 8).
//------------------------------------------------------------------------------
static void bladeSensorSendTelemetry() {
	uint32_t now = millis();
	if (now - bsLastTelemMs < 100) return;
	bsLastTelemMs = now;

	BS3[5] = (uint8_t)(bsRaw & 0xFF);
	BS3[6] = (uint8_t)(bsRaw >> 8);
	uint16_t f16 = (uint16_t)constrain(bsFiltered, 0, 32767);
	BS3[7] = (uint8_t)(f16 & 0xFF);
	BS3[8] = (uint8_t)(f16 >> 8);
	uint16_t t16 = (uint16_t)constrain(bsLimitTop, 0, 32767);
	BS3[9] = (uint8_t)(t16 & 0xFF);
	BS3[10] = (uint8_t)(t16 >> 8);
	uint16_t b16 = (uint16_t)constrain(bsLimitBottom, 0, 32767);
	BS3[11] = (uint8_t)(b16 & 0xFF);
	BS3[12] = (uint8_t)(b16 >> 8);

	uint8_t flags = 0;
	if (bsEnabled) flags |= (1 << 0);
	if (bsInvert) flags |= (1 << 1);
	if (bsAlive && bsAdsFound) flags |= (1 << 2);
	if (bsStopHigh) flags |= (1 << 3);
	if (bsStopLow) flags |= (1 << 4);
	if (bsAdsFound) flags |= (1 << 5);
	BS3[13] = flags;
	BS3[14] = (uint8_t)constrain(bsMargin, 0, 250);

	int32_t hi = (bsLimitTop > bsLimitBottom) ? bsLimitTop : bsLimitBottom;
	int32_t lo = (bsLimitTop > bsLimitBottom) ? bsLimitBottom : bsLimitTop;
	int32_t pct = 255;
	if (hi - lo >= 300) {
		pct = constrain(((bsFiltered - lo) * 100) / (hi - lo), 0, 100);
	}
	BS3[15] = (uint8_t)pct;

	uint8_t flags2 = 0;  // Parche 9b: estado del frenado progresivo
	if (bsBrakeHigh) flags2 |= (1 << 0);
	if (bsBrakeLow) flags2 |= (1 << 1);
	BS3[16] = flags2;
	uint16_t br16 = (uint16_t)constrain(bsBrake, 0, 1000);
	BS3[17] = (uint8_t)(br16 & 0xFF);
	BS3[18] = (uint8_t)(br16 >> 8);

	uint8_t crc = 0;
	for (uint8_t i = 2; i < 5 + BS3[4]; i++) {
		crc += BS3[i];
	}
	BS3[17] = crc;

	Udp.beginPacket(ipDestination, 9999);
	Udp.write(BS3, sizeof(BS3));
	Udp.endPacket();
}

#endif  // BLADE_SENSOR_H
