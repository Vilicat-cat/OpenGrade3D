/* 
 4 Feb 2021, Brian Tischler
 Like all Arduino code - copied from somewhere else :)
 So don't claim it as your own
Changes by Pat
 */
//----------------------------------------------------------
// PARCHES APLICADOS (2026-10-31) - detalle en CAMBIOS_PARCHES.md:
//   1) Failsafe GNSS en SetPWM (neutro si la altura GNSS queda obsoleta)
//   2) Verificacion de CRC en tramas entrantes 0xBA/0xB8 + cota objetivo acotada
//   3) Autodeteccion del GPS probando varios baudios
//   4) Heartbeat hacia AgIO reactivado
//   5) Hemisferios corregidos en pivotLat/pivotLon + limpieza de codigo muerto
//   7) Compilacion multi-.ino robusta: OG3D_Globals.h (ver CAMBIOS_PARCHES.md)
//   8) Telemetria por UDP: PGN 0x6A/0xE2 (27362) visible en el monitor UDP de AgIO
//   9) Sensor Hall de altura de cuchilla en AIN2 del ADS1115 (AiO v4.5): limites de
//      final de carrera capturables desde la pestaña "Cuchilla" de la app (PGN
//      0x61/0xB9) sin recompilar; estado del sensor en PGN 0x6A/0xE3. Detalle en
//      bladeSensor.h y CAMBIOS_PARCHES.md
//----------------------------------------------------------

// it can also be used with the AIO
// uncomment the following line if you're using the All-In-One-Board (proto v5)
//#define isAllInOneBoardProto  //commented for AiO v4
// uncomment the following for debug
//#define debugOG
// uncomment the following line if you're using pins for blade offset
//#define bladeOffsetPropLever
//#define bladeOffsetBtn
#define useLEDs  // LEDs using four outputs, do not use: not implemented

// Parche 2: verificacion de CRC en las tramas entrantes (0x61/0xBA y 0x61/0xB8).
// Ponlo a 0 SOLO si tu version de la app OG3D no envia CRC en estas tramas.
#ifndef VERIFY_INCOMING_CRC
#define VERIFY_INCOMING_CRC 1
#endif
//User set variables
//PWM or relay mode
int32_t joystickVerDeadband = 30;     // the deadband from center to the point it gives a moving signal, the 0-5V range is 0-1023
int32_t joystickVerUpperLimit = 700;  // the point were automode will kick in again, typically pretty high, when you command the valve down fast.
bool proportionalValve = true;
//workswitch or work button
bool workButton = true;  // true for momentary button, false for switch(continus)
//proportional lever
bool manualMovePropLever = true;  //if a lever for manual operation is installed
bool invertManMove = true;
// blade off set choose betwen lever or btn or none.
bool invertBladeOffset = false;
//PWM or relay mode


#ifdef isAllInOneBoardProto

#define PWM_2 5         //onboard driver
#define PWM_1 6         //onboard driver
#define LOCK_PIN 4      //LOCK output
#define AUTOMODE_PIN 2  //this pin must be low (to ground) to activate automode IMP on PCB --Steer -PIN19
#define LEVER_UP A15    // first axle -- WAS signal -PIN 32
#ifdef bladeOffsetBtn
#define BOFFUP_PIN 0  //signal (to GND) to move the blade offset up 1 cm?
#define BOFFDW_PIN 0  //offset down
#endif
#ifdef bladeOffsetPropLever
#define LEVER_SIDE A0  // second axle, if used for blade offset
#endif
//leds
#ifdef useLEDs
#define LED_DW 0    //led down (if used)
#define LED_UP 0    //led up (if used)
#define LED_AUTO 0  //led auto
#define LED_ON 0    //on led
#endif
#else  //AiO v4.5 // pin numbers not set yet

#define DIR_ENABLE 4     //PD4 cytron dir
#define PWM_OUT 2        //PD3  cytron pwm
#define LOCK_PIN 3       //LOCK output
#define AUTOMODE_PIN 32  //this pin must be low (to ground) to activate automode IMP on PCB --the AiOv4 steerPin
#define LEVER_UP A10     // first axle --to AiOv4 pressure pin -- Jumper H16 Pressure
#ifdef bladeOffsetBtn
#define BOFFUP_PIN 0  //signal (to GND) to move the blade offset up 1 cm?
#define BOFFDW_PIN 0  //offset down
#endif
#ifdef bladeOffsetPropLever
#define LEVER_SIDE A0  // second axle, if used for blade offset
#endif
//leds
#ifdef useLEDs
#define LED_DW 38   //led down 
#define LED_UP 27    //led up 
#define LED_AUTO 36  //led auto -- Reverse logic for SpeedPuLse, HIGH it's off, LOW it's ON -- Jumper H11 Closed (GND to Speed-) and Jumper H23 12V
#define LED_ON 5    //on led
#define GGAReceivedLED 13         //Teensy onboard LED
#define Ethernet_Active_LED 6     //Green
#define GPSRED_LED 9              //Red (on)
#define GPSGREEN_LED 10           //Green (rtk)
#endif
#endif
//----------------------------------------------------------
#ifdef isAllInOneBoardProto
String inoVersion = ("\r\nOG3D Ver 2026.12.27 (AIO v5 Proto PCB)");
#else  //AiO v4.5
String inoVersion = ("\r\nOG3D Ver 2026.12.27 (AIO v4 PCB, sensor Hall cuchilla)");
#endif

// if not in eeprom, overwrite
#define EEP_Ident 0x56

#include <Wire.h>
#include <EEPROM.h>
#include "zNMEAParser.h"
#include "OG3D_Globals.h"  // Parche 7: declaraciones compartidas entre archivos .ino
#include "bladeSensor.h"   // Parche 9: sensor Hall de altura (ADS1115 AIN2) + limites de carrera
#ifdef isAllInOneBoardProto
#include <Adafruit_PWMServoDriver.h>
Adafruit_PWMServoDriver outputs = Adafruit_PWMServoDriver(0x44);  //the section and lock driver
#include "outputs.h"
#include "LEDS.h"
LEDS LEDs = LEDS(1000, 255, 64, 127);  // 1000ms RGB update, 255/64/127 RGB brightness balance levels for v5.0a
#endif
/* A parser is declared with 3 handlers at most */
NMEAParser<3> parser;

//Used to set CPU speed
extern "C" uint32_t set_arm_clock(uint32_t frequency);  // required prototype
extern float tempmonGetTemp(void);
elapsedMillis tempChecker;

//----Teensy 4.1 Ethernet--Start---------------------
#include <NativeEthernet.h>
#include <NativeEthernetUdp.h>

struct ConfigIP {
	uint8_t ipOne = 192;
	uint8_t ipTwo = 168;
	uint8_t ipThree = 5;
};
ConfigIP networkAddress;  //3 bytes

// Module IP Address / Port
IPAddress ip = { 0, 0, 0, 155 };
unsigned int localPort = 8888;
unsigned int NtripPort = 2233;

// AOG IP Address / Port
uint8_t ipDestination[] = { 0, 0, 0, 255 };  // sin static: declarado extern en OG3D_Globals.h (Parche 7)
unsigned int AOGPort = 9999;

//MAC address
byte mac[] = { 0x00, 0x00, 0x58, 0x00, 0x00, 0x6E };

// Buffer For Receiving UDP Data
byte udpData[128];  // Incomming Buffer
byte NtripData[512];

// An EthernetUDP instance to let us send and receive packets over UDP
EthernetUDP Udp;
EthernetUDP NtripUdp;

//----Teensy 4.1 Ethernet--End---------------------

//Main loop time variables in microseconds
const uint16_t LOOP_TIME = 5;  //200Hz
uint32_t lastTime = LOOP_TIME;
uint32_t currentTime = LOOP_TIME;
uint32_t watchdogTimer = 0;
uint32_t loopTimer = 0;

//IMU data
bool blink;

//IMU data
float roll = 0;
float pitch = 0;
float yaw = 0;

//Dual data
double baseline = 0;
double rollDual = 0;
double relPosD = 0;
double heading = 0;

//GPS Data
double pivotLat = 0, pivotLon = 0, fixHeading = 0, pivotAltitude = 0;
float utcTime, geoidalGGA;
uint8_t fixTypeGGA, satsGGA;
float hdopGGA, rtkAgeGGA;

//show life in AgIO - v5.5
uint8_t helloAgIO[] = { 0x80, 0x81, 0x7f, 0xC7, 1, 0, 0x47 };
uint32_t helloCounter = 0;

// Parche 8: telemetria por UDP hacia AgIO (PGN 0x6A/0xE2 = 27362), 5 Hz por defecto.
// Misma familia que OG3D[] (0x6A/0xE1): sale por ipDestination:TELEM_PORT (9999 por defecto)
// y AgIO la muestra
// en su monitor UDP (PGN + IP de origen) sin interpretarla como dato.
#define SEND_UDP_TELEMETRY 1  // 0 = desactiva la telemetria por completo
const uint16_t TELEM_MS = 200;  // periodo de envio en ms (200 = 5 Hz)
const uint16_t TELEM_PORT = 9998;  // puerto destino de la telemetria: 9999 = el mismo de AgIO/OG3D.
// Cambialo (p.ej. 9998) si quieres escucharla con Packet Sender en el MISMO PC donde corre AgIO
// (un puerto UDP solo lo puede abrir un programa a la vez; en otro equipo, deja 9999).
uint32_t lastTelemMs = 0;
// [0..1] 0x80 0x81 | [2] 0x6A | [3] 0xE2 | [4] len=34 | [5..38] payload | [39] CRC
uint8_t TELEM[] = {
        0x80, 0x81, 0x6a, 0xe2, 34,
        0, 0, 0, 0,  //  5: fixQualityOG, satNbrOG, fixTypeGGA, flags
        0, 0, 0, 0,  //  9: hdopOG x100 (u16), speedOG x100 (u16)
        0, 0, 0, 0,  // 13: edad GGA ms (u16), watchdogTimer (u16)
        0, 0, 0, 0,  // 17: altitudeOG mm (i32)
        0, 0, 0, 0,  // 21: targetAltitude mm (i32)
        0, 0, 0, 0,  // 25: cutValve (u16), pwmValue (i16, con signo)
        0, 0, 0, 0,  // 29: gpsBaud (u32)
        0, 0, 0, 0,  // 33: uptime s (u32)
        0, 0,        // 37: version del formato (=1), reservado
        0xCC         // 39: CRC (se recalcula en cada envio)
};

//from OG3D board to OG3D 6A E1 -
uint8_t OG3D[] = { 0x80, 0x81, 0x6a, 0xe1, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0xCC };
int16_t OG3DSize = sizeof(OG3D);

//GNSS sent to OG3D
uint8_t GNSS1[] = { 0x80, 0x81, 0x6a, 0xd1, 42, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xCC };
int64_t longitudeOG = 200000000, latitudeOG = 200000000;                                                                          // x 1000 000 000
int32_t altitudeOG = 20000000;                                                                                                    //mm
uint16_t dualHeadingOG = 40000, singleHeadingOG = 40000, imuHeadingOG = 40000;                                                    // x 100
int16_t dualRollOG = 32000, imuRollOG = 32000, imuPitchOG = 32000, imuYawRateOG = 32000, speedOG = 32000, hdopOG = 0, ageOG = 0;  // x100, km/h x 100,
uint8_t fixQualityOG = 0, satNbrOG = 0;

//Blade control variables
byte deadband = 5;
byte cutValve = 100, cutValveReceived = 100;
int32_t targetAltitude = 20000000;
//workSwitch
bool workSwitch = true;  //high is circuit open, low is switch grounded
bool autoEnable = false;
bool settingsRecieved = false;
int32_t dataGNSSrecieved = 180;
// Parche 1: edad maxima de la altura GNSS. Si la ultima GGA es mas antigua que esto,
// la altura se considera obsoleta y el control automatico pasa a neutro.
// 600 ms cubre GGA a 2 Hz o mas rapidas.
const uint32_t GNSS_FRESH_MS = 600;
uint32_t lastGGAms = 0;  // millis() de la ultima GGA recibida (se fija en GGA_Handler)
byte multipleValue = 0;
//pwm variables
byte integralMultiplier = 0;
int32_t pwmGainUp = 0, pwmMinUp = 0, pwmGainDw = 0, pwmMinDw = 0, pwmMaxUp = 0, pwmMaxDw = 0;
int32_t pwmDrive = 0, pwmValue = 0;
int32_t pwmValueCalc = 0;
int32_t lastCutValve = 100;

//AutoControl switch button  ***********************************************************************************************************
byte currentState = 1;
byte reading;
byte previous = 0;

//BladeOffset stuff ************************************************************
int32_t bladeOffsetIn = 0, bladeOffsetOut = 0;

byte bOUprevious = 0;
byte bODprevious = 0;

int32_t leverUpValue = 512;
int32_t leverUpValueRaw = 512;
int32_t leverUpCenterValue = 512;
int32_t leverSideValue = 0;
int32_t LeverPushValue = 0;
int32_t onLedTime = 0;
int32_t autoLedTime = 0;

//*******************************************************************************

void setup() {
	delay(500);                //Small delay so serial can monitor start up
	set_arm_clock(150000000);  //Set CPU speed to 150mhz
	Serial.print("CPU speed set to: ");
	Serial.println(F_CPU_ACTUAL);

	pinMode(13, OUTPUT);
#ifdef isAllInOneBoardProto
	pinMode(PWM_1, OUTPUT);
	pinMode(PWM_2, OUTPUT);
	pinMode(LOCK_PIN, OUTPUT);
	analogWriteFrequency(PWM_1, 100);  // 4482 hz max (FlexPWM)
	analogWriteFrequency(PWM_2, 100);  // 4482 hz max (FlexPWM)
#else
	pinMode(DIR_ENABLE, OUTPUT);
	pinMode(PWM_OUT, OUTPUT);
	pinMode(LOCK_PIN, OUTPUT);
	digitalWrite(LOCK_PIN, LOW); // Block at start
	analogWriteFrequency(PWM_OUT, 100);  // 4482 hz max (FlexPWM)
#endif
	//keep pulled high and drag low to activate, noise free safe
	pinMode(AUTOMODE_PIN, INPUT_PULLUP);
	pinMode(LEVER_UP, INPUT_DISABLE);
#ifdef bladeOffsetBtn
	pinMode(BOFFUP_PIN, INPUT_PULLUP);
	pinMode(BOFFDW_PIN, INPUT_PULLUP);
#endif
#ifdef bladeOffsetPropLever
	pinMode(LEVER_SIDE, INPUT_DISABLE);
#endif
#if defined(useLEDs) && !defined(isAllInOneBoardProto)  // Parche: LEDs GPIO = placa AiO v4.5 (la v5 usa PCA9685)
	pinMode(LED_DW, OUTPUT);
	pinMode(LED_UP, OUTPUT);
	digitalWrite(LED_AUTO, HIGH); // Reverse logic for SpeedPuLse, HIGH it's off, LOW it's ON
	pinMode(LED_ON, OUTPUT);
	pinMode(GGAReceivedLED, OUTPUT);
    pinMode(Ethernet_Active_LED, OUTPUT);
    pinMode(GPSRED_LED, OUTPUT);
    pinMode(GPSGREEN_LED, OUTPUT);

	digitalWrite(LED_DW, LOW);
	digitalWrite(LED_UP, LOW);
	digitalWrite(LED_AUTO, HIGH);  // Parche: logica invertida, HIGH = apagado al arrancar
	digitalWrite(LED_ON, LOW);
	digitalWrite(GGAReceivedLED, LOW);
	digitalWrite(Ethernet_Active_LED, LOW);
	digitalWrite(GPSRED_LED, LOW);
	digitalWrite(GPSGREEN_LED, LOW);
#endif
	//set up communication

	Serial.begin(115200);
	analogWriteResolution(12);
	delay(100);
#ifdef isAllInOneBoardProto
	Wire.begin();
	delay(100);
	digitalWrite(LOCK_PIN, LOW);
	delay(2);
	LEDs.init();
	LEDs.set(LED_ID::PWR_ETH, PWR_ETH_STATE::PWR_ON);
	delay(2);
	outputsInit();
	LEDs.updateLoop();  //init the PCA
	delay(50);
	outputsStart();  // this gives the 30us pulse to exit fault mode.
#endif

	ReadFromEEPROM();
	bladeSensorSetup();       // Parche 9: busca el ADS1115 (0x48/0x49) y deja AIN2 en conversion continua
	bladeSensorReadEEPROM();  // Parche 9: recupera los limites capturados desde la app

	//----Teensy 4.1 Ethernet--Start---------------------

	delay(500);

	Ethernet.begin(mac, 0);  // Start Ethernet with IP 0.0.0.0
	if (manualMovePropLever) {
		// calbrate to center
		int32_t centerCal = 0;
		leverUpCenterValue = 0;
		centerCal = analogRead(LEVER_UP);
		if (invertManMove) centerCal = map(centerCal, 0, 1023, 1023, 0);
		leverUpCenterValue += centerCal;
		delay(1);
		centerCal = analogRead(LEVER_UP);
		if (invertManMove) centerCal = map(centerCal, 0, 1023, 1023, 0);
		leverUpCenterValue += centerCal;
		delay(1);
		centerCal = analogRead(LEVER_UP);
		if (invertManMove) centerCal = map(centerCal, 0, 1023, 1023, 0);
		leverUpCenterValue += centerCal;
		delay(1);
		centerCal = analogRead(LEVER_UP);
		if (invertManMove) centerCal = map(centerCal, 0, 1023, 1023, 0);
		leverUpCenterValue += centerCal;

		leverUpCenterValue = (leverUpCenterValue >> 2);
	}
	delay(200);

	//grab the ip from EEPROM
	ip[0] = networkAddress.ipOne;
	ip[1] = networkAddress.ipTwo;
	ip[2] = networkAddress.ipThree;

	ipDestination[0] = networkAddress.ipOne;
	ipDestination[1] = networkAddress.ipTwo;
	ipDestination[2] = networkAddress.ipThree;

	Ethernet.setLocalIP(ip);  // Change IP address to IP set by user
	Serial.println("\r\nEthernet status OK");
	Serial.print("IP set Manually: ");
	Serial.println(Ethernet.localIP());

	// Udp.begin(localPort);
	NtripUdp.begin(NtripPort);

	if (Udp.begin(localPort))  // Eth_UDP.h
	{
#ifdef isAllInOneBoardProto
		LEDs.set(LED_ID::PWR_ETH, PWR_ETH_STATE::ETH_READY);
#else
// v4.5 uses the normal Ethernet UDP driver; no proto-only LED driver is present here.
		Serial.println(F("AIO v4.5 Ethernet UDP ready"));
#endif
	} else {
#ifdef isAllInOneBoardProto
		LEDs.set(LED_ID::PWR_ETH, PWR_ETH_STATE::NO_ETH);
#else
		Serial.println(F("AIO v4.5 Ethernet UDP not ready"));
#endif
	}
	GPS_setup();

	//----Teensy 4.1 Ethernet--End---------------------

#ifdef isAllInOneBoardProto
	LEDs.set(LED_ID::STEER, STEER_STATE::AUTOSTEER_READY);
	LEDs.updateLoop();
#else  //v4.5
  // This branch is intentionally active for the v4.5 board.
	// The v4.5 firmware uses the standard GPIO/UDP path instead of the proto-only LED driver.
	Serial.println(F("AIO v4.5 path selected"));
#endif

	Serial.print(inoVersion);
	Serial.println("\r\nSetup complete, waiting for OG3D");
}
// End of Setup

void loop() {

	currentTime = millis();

	//--Main Timed Loop----------------------------------
	if (currentTime - lastTime >= LOOP_TIME) {  //200Hz
		lastTime = currentTime;
		loopTimer++;

#ifdef isAllInOneBoardProto
		LEDs.updateLoop();
#endif

		//read the inputs for manual blade controls at 200hz
		if (manualMovePropLever) {
			//if a lever for manual operation is installed
			leverUpValueRaw = analogRead(LEVER_UP);  //
			if (invertManMove) leverUpValueRaw = map(leverUpValueRaw, 0, 1023, 1023, 0);

			leverUpValue += leverUpValueRaw;
			leverUpValue = leverUpValue >> 1;
		}  //else leverUpValue = leverUpCenterValue; 512 at start.
		//0 lift -- 512 neutral-- 1023 lower

		if (dataGNSSrecieved++ >= 200) {
			dataGNSSrecieved = 180;
			altitudeOG = 22000000;
		}
		//If connection lost to AgOpenGPS, the watchdog will count up
		if (watchdogTimer++ > 250) watchdogTimer = 150;

		if (dataGNSSrecieved <= 95 || (loopTimer >= 40 && watchdogTimer >= 149) || (watchdogTimer == 2 && dataGNSSrecieved >= 170))
		//the loop trigger if a GNSS posititon is received, or blade data without GNSS, or 200ms Without any data
		{
			if (dataGNSSrecieved <= 100) dataGNSSrecieved = 100;
			loopTimer = 0;

// On LED settings (parche: estado del enlace consolidado; se elimino el bloque duplicado de mas abajo)
// Parche 0k: los LEDs GPIO de estado solo existen en la placa AiO v4.5
#if defined(useLEDs) && !defined(isAllInOneBoardProto)
			if (Ethernet.linkStatus() == LinkON) {
				digitalWrite(LED_ON, LOW);  // logica invertida: LOW = encendido
				digitalWrite(Ethernet_Active_LED, HIGH);
			} else {
				digitalWrite(LED_ON, HIGH);
				digitalWrite(Ethernet_Active_LED, LOW);
			}

// auto LED settings
			if (workSwitch == 0)  // Auto mode -- Reverse logic for SpeedPuLse, HIGH it's off, LOW it's ON 
			{

				if (autoEnable) {
					digitalWrite(LED_AUTO, LOW);
					autoLedTime = 0;
				} else {
					if (autoLedTime > 7) autoLedTime = 0;
					if (autoLedTime > 3) digitalWrite(LED_AUTO, LOW);
					else digitalWrite(LED_AUTO, HIGH);
					autoLedTime++;
				}
			} else {
				digitalWrite(LED_AUTO, HIGH);
				autoLedTime = 0;
			}

			// GGA received recently
			if (dataGNSSrecieved < 90) {
				digitalWrite(GGAReceivedLED, HIGH);
			} else {
				digitalWrite(GGAReceivedLED, LOW);
			}

// GPS fix status
			bool gpsValid = (fixTypeGGA >= 1 && fixTypeGGA <= 6);
			bool rtkFix = (fixTypeGGA == 4 || fixTypeGGA == 5);

			if (!gpsValid) {
				digitalWrite(GPSRED_LED, HIGH);
				digitalWrite(GPSGREEN_LED, LOW);
			} else if (rtkFix) {
				digitalWrite(GPSRED_LED, LOW);
				digitalWrite(GPSGREEN_LED, HIGH);
			} else {
				digitalWrite(GPSRED_LED, HIGH);
				digitalWrite(GPSGREEN_LED, LOW);
			}
#endif

//safety - turn off if confused
			if (watchdogTimer > 140) {
				workSwitch = 1;
				cutValve = 100;
				targetAltitude = 22000000;
			} else {
				//read the  work switch
				if (workButton) {
					//steer Button momentary

					reading = digitalRead(AUTOMODE_PIN);
					if (reading == LOW && previous == HIGH) {
						if (currentState == 1) {
							currentState = 0;
							workSwitch = 0;
						} else {
							currentState = 1;
							workSwitch = 1;
						}
					}
					previous = reading;

				} else workSwitch = digitalRead(AUTOMODE_PIN);  // read work switch
			}

			//BladeOffset ************************************************
#ifdef bladeOffsetPropLever
			leverSideValue = analogRead(LEVER_SIDE);
			leverSideValue = map(leverSideValue, 0, 1023, 0, 5);
			if (invertBladeOffset) leverSideValue = map(leverSideValue, 0, 5, 5, 0);
			//0 offset down -- 2 neutral -- 4-5 offset up

			if (leverSideValue >= 4 && bOUprevious == HIGH) {
				bladeOffsetOut++;
			}
			if (leverSideValue == 0 && bOUprevious == HIGH) {
				bladeOffsetOut--;
			}
			if (leverSideValue >= 1 && leverSideValue <= 3) bOUprevious = HIGH;
			else bOUprevious = LOW;
#endif

#ifdef bladeOffsetBtn
			reading = digitalRead(BOFFUP_PIN);
			if (reading == LOW && bOUprevious == HIGH) {
				bladeOffsetOut++;
			}
			bOUprevious = reading;

			reading = digitalRead(BOFFDW_PIN);
			if (reading == LOW && bODprevious == HIGH) {
				bladeOffsetOut--;
			}
			bODprevious = reading;
#endif

			//section relays
			SetPWM();
			SendUDPbladeData();

#ifdef useLEDs
			if (pwmValue < 0) {
				digitalWrite(LED_DW, HIGH);  // lowering the blade
				digitalWrite(LED_UP, LOW);
			}
			if (pwmValue > 0) {
				digitalWrite(LED_UP, HIGH);  // lift the blade
				digitalWrite(LED_DW, LOW);
			}
			if (pwmValue == 0) {
				digitalWrite(LED_UP, LOW);
				digitalWrite(LED_DW, LOW);
			}
#endif
		}
		//send empty pgn to AgIO to show activity (parche 4: reactivado, ~1 Hz)
		if (++helloCounter > 200) {
			Udp.beginPacket(ipDestination, AOGPort);
			Udp.write(helloAgIO, sizeof(helloAgIO));
			Udp.endPacket();
			helloCounter = 0;
		}
		// Parche 8: telemetria por UDP (PGN 0x6A/0xE2) para el monitor UDP de AgIO
#if SEND_UDP_TELEMETRY
		if (millis() - lastTelemMs >= TELEM_MS) {
			lastTelemMs = millis();
			sendTelemetry();
		}
#endif
	}  //end of main timed loop

	//This runs continuously, outside of the timed loop, keeps checking for new udpData, etc
	//delay(1);

	//**GPS**
	Panda_GPS();
	Forward_Ntrip();

	// Parche 9: lectura del sensor Hall (50 ms) y telemetria 0x6A/0xE3 (100 ms),
	// ambos autotemporizados; corren aunque no llegue GNSS ni tramas 0xBA
	bladeSensorTask();
	bladeSensorSendTelemetry();

	//Check for UDP Packet
	int packetSize = Udp.parsePacket();
	if (packetSize) {
		//Serial.println("UDP Data Avalible");
		udpMessageRecv(packetSize);
	}
}  // end of main loop

//********************************************************************************

// Parche 2: verifica el CRC (suma de bytes) de una trama entrante 0x80 0x81.
// Formato igual al de las tramas que envia este modulo:
// [0..1] 0x80 0x81 | [2] src | [3] PGN | [4] longitud payload | [5..4+len] payload | [5+len] CRC
bool validChecksum(byte *inData, int packetSize) {
	byte len = inData[4];
	if (len > 120) return false;                  // no cabe en udpData[128]
	if (packetSize < (int)len + 6) return false;  // paquete truncado
	uint8_t crc = 0;
	for (uint8_t i = 2; i < 5 + (uint8_t)len; i++) {
		crc += inData[i];
	}
	return (crc == inData[5 + (uint8_t)len]);
}

void udpMessageRecv(int sizeToRead) {
	if (sizeToRead > 128) sizeToRead = 128;
	IPAddress src_ip = Udp.remoteIP();
	Udp.read(udpData, sizeToRead);

	if (udpData[0] == 0x80 && udpData[1] == 0x81)  //Data
	{
		if (udpData[2] == 0x7F) {
			if (udpData[3] == 201) {
				//make really sure this is the subnet pgn
				if (udpData[4] == 5 && udpData[5] == 201 && udpData[6] == 201) {
					networkAddress.ipOne = udpData[7];
					networkAddress.ipTwo = udpData[8];
					networkAddress.ipThree = udpData[9];

					//save in EEPROM and restart
					EEPROM.put(60, networkAddress);
					SCB_AIRCR = 0x05FA0004;  //Teensy Reset
				}
			}  //end 201

			//Who Am I ?
			else if (udpData[3] == 202) {
				//make really sure this is the reply pgn
				if (udpData[4] == 3 && udpData[5] == 202 && udpData[6] == 202) {
					//hello from AgIO
					uint8_t scanReply[] = { 128, 129, 126, 203, 7,
						                      ip[0], ip[1], ip[2], 155, src_ip[0], src_ip[1], src_ip[2], 23 };

					//checksum
					int16_t CK_A = 0;
					for (uint8_t i = 2; i < sizeof(scanReply) - 1; i++) {
						CK_A = (CK_A + scanReply[i]);
					}
					scanReply[sizeof(scanReply) - 1] = CK_A;

					static uint8_t ipDest[] = { 255, 255, 255, 255 };
					uint16_t portDest = 9999;  //AOG port that listens

					//off to AOG
					Udp.beginPacket(ipDest, portDest);
					Udp.write(scanReply, sizeof(scanReply));
					Udp.endPacket();

					Serial.print("\r\nAdapter IP: ");
					Serial.print(src_ip[0]);
					Serial.print(" . ");
					Serial.print(src_ip[1]);
					Serial.print(" . ");
					Serial.print(src_ip[2]);
					Serial.print(" . ");
					Serial.print(src_ip[3]);

					Serial.print("\r\nModule  IP: ");
					Serial.print(ip[0]);
					Serial.print(" . ");
					Serial.print(ip[1]);
					Serial.print(" . ");
					Serial.print(ip[2]);
					Serial.print(" . ");
					Serial.print(ip[3]);
					Serial.println();

					Serial.println(inoVersion);
					Serial.println();
				}
			}  // end 202
		}    //end 7F
		else if (udpData[2] == 0x61) {
			if (udpData[3] == 0xBA)  //data from OG3D
			{
				//Data recieved, 0x61, 0xBA, 8, targetAltitude(32bits), cutValveReceived, bladeOffsetIn, not used, not used, CRC
				if (udpData[4] != 8) return;  // longitud de payload inesperada
#if VERIFY_INCOMING_CRC
				if (!validChecksum(udpData, sizeToRead)) return;  // paquete corrupto: se descarta
#endif
#ifdef isAllInOneBoardProto
				LEDs.set(LED_ID::PWR_ETH, PWR_ETH_STATE::AGIO_CONNECTED);
#endif
				//reset watchdog
				watchdogTimer = 0;
				// Extract 32-bit signed target altitude starting at index 5 (Bytes 5, 6, 7, 8)
				memcpy(&targetAltitude, &udpData[5], sizeof(int32_t));

				// Parche 2: acota la cota objetivo a un rango fisico razonable (-1000 m .. +22000 m).
				// Los valores >= 20000000 son el centinela "sin objetivo" (modo manual) y se respetan.
				if (targetAltitude < -1000000) targetAltitude = -1000000;
				if (targetAltitude > 22000000) targetAltitude = 22000000;

				// Extract remaining payload single-byte indices
				cutValveReceived = udpData[9];
				bladeOffsetIn = udpData[10];
				// udpData[11] -> not used
				// udpData[12] -> not used
				// udpData[13] -> CRC (verificado arriba)
			} else if (udpData[3] == 0xB8)  //settings from OG3D
			{
				if (udpData[4] != 8) return;  // longitud de payload inesperada
#if VERIFY_INCOMING_CRC
				if (!validChecksum(udpData, sizeToRead)) return;  // paquete corrupto: no se toca la EEPROM
#endif
				digitalWrite(13, HIGH);
				pwmGainUp = (int32_t)udpData[5] << 2;
				pwmGainDw = (int32_t)udpData[6] << 2;
				pwmMinUp = (int32_t)udpData[7] << 4;
				pwmMinDw = (int32_t)udpData[8] << 4;
				pwmMaxUp = (int32_t)udpData[9] << 4;
				pwmMaxDw = (int32_t)udpData[10] << 4;
				integralMultiplier = udpData[11];
				deadband = udpData[12];

				SaveToEEPROM();
				settingsRecieved = true;
			} else if (udpData[3] == 0xB9)  // Parche 9: limites de carrera del sensor Hall desde la pestaña "Cuchilla"
			{
				if (udpData[4] != 12) return;  // longitud de payload inesperada
#if VERIFY_INCOMING_CRC
				if (!validChecksum(udpData, sizeToRead)) return;  // paquete corrupto: no se toca la EEPROM
#endif
				bladeSensorSetFromPgn(&udpData[5]);
			}
		}
	}  //end if 80 81
}  //end udp callback

void SetPWM(void) {
	int32_t leverCenterDeadbandUnder = leverUpCenterValue - joystickVerDeadband;
	int32_t leverCenterDeadbandAbove = leverUpCenterValue + joystickVerDeadband;
	if (workSwitch) autoEnable = true;                                // if auto switch is tourned off turn on AutoEnable for the next time auto switch will be turned on
	if (leverUpValue < leverCenterDeadbandUnder) autoEnable = false;  //turn off automode when lifting the blade
	if (leverUpValue > joystickVerUpperLimit) autoEnable = true;      // tur on automode when lever is fully presed for lowering the blade

	pwmValue = 0;

	//Use the GNSS height is available
	if (targetAltitude < 20000000) {
		// FAILSAFE GNSS (parche 1): si la ultima GGA es demasiado antigua, altitudeOG ya
		// no es valido y NO se debe actuar sobre el: se fuerza el neutro aunque haya objetivo.
		if (millis() - lastGGAms < GNSS_FRESH_MS) {
			// reel minus target plus 100. 100 is on target, <100 is too low, lift, >100 is too high, lower
			cutValve = (uint8_t)constrain(altitudeOG - targetAltitude + 100, 0, 200);
		} else {
			cutValve = 100;  // neutro: ni subir ni bajar hasta tener altura fresca
		}
	} else cutValve = cutValveReceived;

	if (!workSwitch && autoEnable)  // Auto mode
	{
		// Local processing optimization variables
		int32_t error = (int32_t)cutValve - 100;  // Positive if too high, Negative if too low
		int32_t absError = abs(error);

		// 1. Calculate raw target PWM based on deadbands
		if (absError <= deadband) {
			pwmValue = 0;
		} else if (error > 0)  // Lower the blade (pwmValue is negative)
		{
			pwmValue = -((error - deadband) * pwmGainDw + pwmMinDw);
		} else  // Lift the blade (pwmValue is positive)
		{
			pwmValue = -((error + deadband) * pwmGainUp - pwmMinUp);
		}

		// 2. DAMPING AND DERIVATIVE CALCULATIONS
		if (error != 0 && pwmValue != 0) {
			// If the blade approaches the center quickly, this drops PWM to zero instantly.
			// 2. PROXIMITY-BASED DAMPING AND DERIVATIVE CALCULATIONS

			// Calculate the real physical movement velocity of the valve/blade
			// (Positive if moving up, Negative if moving down)
			int32_t valveVelocity = (int32_t)cutValve - (int32_t)lastCutValve;

			// ONLY APPLY DAMPING IF: The blade is actively moving TOWARDS the center line (100)
			// - Error > 0 (too high) AND Velocity < 0 (moving down)
			// - Error < 0 (too low)  AND Velocity > 0 (moving up)
			if (integralMultiplier > 0 && ((error > 0 && valveVelocity < 0) || (error < 0 && valveVelocity > 0))) {
				// PROXIMITY BRAKING FORMULA (Pure Integer Math):
				// We square the velocity, multiply by your 0-255 byte factor, and divide by remaining error.
				int32_t proximityBrake = (valveVelocity * valveVelocity * (int32_t)integralMultiplier) / absError;

				// Oppose the ongoing movement to soften the landing near the deadband zone
				if (error > 0) {
					pwmValue += proximityBrake;      // Reduces negative downward PWM (brings it closer to 0)
					if (pwmValue > 0) pwmValue = 0;  // Prevent braking from reversing the valve direction
				} else {
					pwmValue -= proximityBrake;      // Reduces positive upward PWM
					if (pwmValue < 0) pwmValue = 0;  // Prevent braking from reversing the valve direction
				}
			}
		}

		// 3. Ultra-fast hardware boundary clamping using native constrain rules
		if (error > 0)  // Guarding downward movements
		{
			pwmValue = constrain(pwmValue, -pwmMaxDw, 0);
			if (pwmValue > -pwmMinDw) pwmValue = 0;  // Enforce minimum pressure floor
		} else                                     // Guarding upward movements
		{
			pwmValue = constrain(pwmValue, 0, pwmMaxUp);
			if (pwmValue < pwmMinUp) pwmValue = 0;  // Enforce minimum pressure floor
		}

		pwmDrive = abs(pwmValue);
		lastCutValve = cutValve;
	} else  // Manual Mode (Lever operations)
	{
		pwmDrive = 0;
		lastCutValve = 100;

		if (leverUpValue < leverCenterDeadbandUnder)  // Lifting the blade range 480 down to 0
		{
			pwmValueCalc = (int)(((float)(leverCenterDeadbandUnder - leverUpValue) / leverCenterDeadbandUnder) * (pwmMaxUp - pwmMinUp)) + pwmMinUp;
			pwmValue = constrain(pwmValueCalc, pwmMinUp, pwmMaxUp);
		} else if (leverUpValue > leverCenterDeadbandAbove)  // Lowering the blade range 540 up to 1024
		{
			pwmValueCalc = (int)(((float)(leverUpValue - leverCenterDeadbandAbove) / (1024.0f - leverCenterDeadbandAbove)) * -(pwmMaxDw - pwmMinDw)) - pwmMinDw;
			pwmValue = constrain(pwmValueCalc, -pwmMaxDw, -pwmMinDw);
		} else {
			pwmValue = 0;
		}

		pwmDrive = abs(pwmValue);
	}

	// Parche 9: limites de final de carrera del pistón (sensor Hall en AIN2 del
	// ADS1115). Corta la valvula (neutro) en manual Y en automatico antes de tocar
	// las salidas; sin sensor o limites desactivados no cambia nada.
	bladeLimitStop(pwmValue);
	pwmDrive = abs(pwmValue);

#ifdef isAllInOneBoardProto
	if (pwmValue == 0)  // dont move
	{
		analogWrite(PWM_2, 0);
		analogWrite(PWM_1, 0);
	} else if (pwmValue > 0)  // lift
	{
		digitalWrite(LOCK_PIN, HIGH);
		analogWrite(PWM_2, 0);
		analogWrite(PWM_1, pwmDrive);
	} else  //lower
	{
		digitalWrite(LOCK_PIN, HIGH);
		analogWrite(PWM_2, pwmDrive);
		analogWrite(PWM_1, 0);
	}
#else  //AiO v4.5

	if (pwmDrive > 0 || (!workSwitch && autoEnable)) {
    digitalWrite(LOCK_PIN, HIGH);
    } else {
    digitalWrite(LOCK_PIN, LOW);
    }
		
	if (pwmValue < 0)                    // lowering the blade
	{
		digitalWrite(DIR_ENABLE, HIGH);
		//Serial.print("1,");
	} else {
		digitalWrite(DIR_ENABLE, LOW);
		//Serial.print("0,");
	}

	if (proportionalValve) analogWrite(PWM_OUT, pwmDrive);
	else {
		if (pwmDrive > 2) analogWrite(PWM_OUT, 4095);
		else analogWrite(PWM_OUT, 0);
	}
#endif
	//fill byte multipleValue,
	//bit 0 is 1 if pwmValue > 0
	//bit 1 is 1 if pwmValue < 0
	//bit 2 = bool workSwitch
	//bit 3 = bool autoEnable
	multipleValue = 0;
	if (pwmValue > 0) multipleValue |= (1 << 0);
	if (pwmValue < 0) multipleValue |= (1 << 1);
	if (workSwitch) multipleValue |= (1 << 2);
	if (autoEnable) multipleValue |= (1 << 3);
}

void SaveToEEPROM() {
	EEPROM.put(4, pwmGainUp);
	EEPROM.put(8, pwmMinUp);
	EEPROM.put(12, pwmGainDw);
	EEPROM.put(16, pwmMinDw);
	EEPROM.put(20, pwmMaxUp);
	EEPROM.put(24, pwmMaxDw);
	EEPROM.update(28, integralMultiplier);
	EEPROM.update(32, deadband);
	EEPROM.update(2, EEP_Ident);
	EEPROM.put(60, networkAddress);
}

void ReadFromEEPROM() {
	int checkValue;
	checkValue = EEPROM.read(2);
	if (checkValue == EEP_Ident) {
		EEPROM.get(4, pwmGainUp);
		EEPROM.get(8, pwmMinUp);
		EEPROM.get(12, pwmGainDw);
		EEPROM.get(16, pwmMinDw);
		EEPROM.get(20, pwmMaxUp);
		EEPROM.get(24, pwmMaxDw);
		integralMultiplier = EEPROM.read(28);
		deadband = EEPROM.read(32);
		EEPROM.get(60, networkAddress);
	} else {  // default values
		pwmGainUp = 40;
		pwmMinUp = 1100;
		pwmGainDw = 40;
		pwmMinDw = 1100;
		pwmMaxUp = 2880;
		pwmMaxDw = 2880;
		integralMultiplier = 20;
		deadband = 5;
		networkAddress = { 192, 168, 5 };
	}
}

void SendUDPbladeData() {
	//Send OG3D uint8_t OG3D[] = { 0x80, 0x81, 0x6a, 0xe1, 8, multipleStatus, pwmDrive, cutValve, bladeOffsetOut, leverUpValue, leverSideValue, not used, pwmHist, 0xCC };
	OG3D[0] = 0x80;  // Preamble 1
	OG3D[1] = 0x81;  // Preamble 2
	OG3D[2] = 0x6a;  // Source address
	OG3D[3] = 0xe1;  // Response PGN ID
	OG3D[4] = 8;     // Length of payload data blocks (Bytes 5 to 12)

	// Map status bytes directly into global buffer slots
	OG3D[5] = multipleValue;
	OG3D[6] = (uint8_t)(pwmDrive >> 4);  // Single byte approximation
	OG3D[7] = cutValve;
	OG3D[8] = bladeOffsetOut;
	OG3D[9] = (uint8_t)(leverUpValue >> 2);
	OG3D[10] = leverSideValue;
	OG3D[11] = 0;  // Not used / Padding slot
	OG3D[12] = 0;  // reservado (antes pwmHist; nunca se calculaba)

	// 3. Fast CRC checksum calculation over the global frame indexes
	uint8_t calculatedCrc = 0;
	for (int i = 2; i < 13; i++) {
		calculatedCrc += OG3D[i];
	}
	OG3D[13] = calculatedCrc;

	// 4. Send the updated global frame via UDP
	Udp.beginPacket(ipDestination, 9999);
	Udp.write(OG3D, 14);  // We pass 14 bytes explicitly
	Udp.endPacket();
}

//------------------------------------------------------------------------------
// Parche 8: rellena y envia la telemetria (PGN 0x6A/0xE2) a ipDestination:TELEM_PORT
// Formato y CRC identicos al resto de tramas del modulo. Payload (34 bytes,
// little-endian): detalle completo en CAMBIOS_PARCHES.md (Parche 8).
//------------------------------------------------------------------------------
static inline void putU16(uint8_t *p, uint16_t v) {
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)(v >> 8);
}

static inline void putU32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)((v >> 8) & 0xFF);
	p[2] = (uint8_t)((v >> 16) & 0xFF);
	p[3] = (uint8_t)(v >> 24);
}

#if SEND_UDP_TELEMETRY
void sendTelemetry() {
	uint32_t ggaAge = millis() - lastGGAms;
	if (ggaAge > 0xFFFF) ggaAge = 0xFFFF;

	TELEM[5] = fixQualityOG;
	TELEM[6] = satNbrOG;
	TELEM[7] = fixTypeGGA;

	uint8_t flags = 0;
	if (workSwitch) flags |= (1 << 0);        // b0: 1 = manual / seguro
	if (autoEnable) flags |= (1 << 1);        // b1: auto habilitado
	if (pwmValue > 0) flags |= (1 << 2);      // b2: ordenando subir
	if (pwmValue < 0) flags |= (1 << 3);      // b3: ordenando bajar
	if (millis() - lastGGAms < GNSS_FRESH_MS) flags |= (1 << 4);  // b4: GNSS fresco (Parche 1)
	if (settingsRecieved) flags |= (1 << 5);  // b5: ajustes 0xB8 recibidos
	TELEM[8] = flags;

	putU16(&TELEM[9], (uint16_t)hdopOG);
	putU16(&TELEM[11], (uint16_t)speedOG);
	putU16(&TELEM[13], (uint16_t)ggaAge);
	putU16(&TELEM[15], (uint16_t)watchdogTimer);
	putU32(&TELEM[17], (uint32_t)altitudeOG);
	putU32(&TELEM[21], (uint32_t)targetAltitude);
	putU16(&TELEM[25], (uint16_t)cutValve);
	putU16(&TELEM[27], (uint16_t)pwmValue);
	putU32(&TELEM[29], gpsBaud);
	putU32(&TELEM[33], millis() / 1000);
	TELEM[37] = 1;  // version del formato de telemetria
	TELEM[38] = 0;  // reservado

	uint8_t crc = 0;
	for (uint8_t i = 2; i < 5 + TELEM[4]; i++) {
		crc += TELEM[i];
	}
	TELEM[39] = crc;

	Udp.beginPacket(ipDestination, TELEM_PORT);
	Udp.write(TELEM, sizeof(TELEM));
	Udp.endPacket();
}
#endif  // SEND_UDP_TELEMETRY
