//#######################################################################################################
//##                    This Plugin is only for use with the RFLink software package                   ##
//##                                 Plugin-052: EMOS E6016 / E6018                                    ##
//#######################################################################################################
/*********************************************************************************************\
 * This plugin takes care of decoding the EMOS E6016 / E6018 outdoor sensors, 433.92 MHz.
 * The outdoor sensor of the Inovalley SM106 weather station uses the same packet.
 *
 * License            : This code is free for use in any open source project when this header is included.
 *                      Usage of any parts of this code in a commercial application is prohibited!
 *********************************************************************************************
 * Technical Information:
 * Protocol documented by rtl_433 (emos_e6016.c), checked against captures of an Inovalley SM106 sensor.
 *
 * PWM, one packet about once a minute (or on TX button press), sent 6 times in a row without a pause:
 *   sync: 1836 us mark, 280 us space
 *   bit 0: 265 us mark, 804 us space
 *   bit 1: 787 us mark, 280 us space
 *
 * Packet, 120 bits:
 * AAAAAAAA AAAAAAAA AAAAAAAA BBBBBBBB CCDDDDDD DDDDDDDD DDDDDDDD DDDDDDDD DDEEFFFF FFFFFFFF
 * GGGGGGGG HHHHHHHH IIIIJKLL MMMMMMMM NNNNNNNN
 *
 * A = Model, always AAA583
 * B = Sensor ID
 * C = Variant, 2 = E6016 (wind and DCF77 clock), 0 = E6018 (no wind, free-running clock)
 * D = Date and time, not reported
 * E = Channel - 1
 * F = Temperature, 12 bits signed, in 0.1 degrees Celsius
 * G = Humidity
 * H = Wind speed, in 0.295 m/s, reported for the E6016 only
 * I = Wind direction, in 22.5 degrees steps, reported for the E6016 only
 * J = Unknown
 * K = Battery, 1 = low: the station then shows its half-empty battery (rtl_433 reads it the other way round)
 * L = Unknown
 * M = Checksum, sum of the first 13 bytes
 * N = Repeat counter, 0 to 5
 *
 * Sample:
 * AA A5 83 49 0F 10 80 70 00 E8 17 00 04 2D 01
 * 20;XX;Emos;ID=4901;TEMP=00e8;HUM=23;BAT=LOW;
 * An E6016 also gives the wind: 20;XX;Emos;ID=4901;TEMP=00e8;HUM=23;BAT=OK;WINDIR=004;WINSP=0213;
 \*********************************************************************************************/
#define EMOS_PLUGIN_ID 052
#define PLUGIN_DESC_052 "Emos"
#define EMOS_WIND_STEP 1062 // wind speed unit, 0.295 m/s, in 0.001 km/h

#ifdef PLUGIN_052
#include "../4_Display.h"
#include "../7_Utils.h"

boolean Plugin_052(byte function, const char *string)
{
   const uint8_t EMOS_BitCount = 120;
   const uint8_t EMOS_ByteCount = EMOS_BitCount / 8;
   const uint8_t EMOS_ChecksumIndex = 13;
   const int EMOS_PacketPulses = EMOS_BitCount * 2;

   // A sync (mark and space) and one packet, the space of the last bit may be missing
   if (RawSignal.Number < EMOS_PacketPulses + 1)
      return false;

   const uint16_t EMOS_SyncMinDuration = 1500 / RawSignal.Multiply;
   const uint16_t EMOS_SyncMaxDuration = 2200 / RawSignal.Multiply;
   const uint16_t EMOS_ShortPulseMinDuration = 130 / RawSignal.Multiply;
   const uint16_t EMOS_ShortPulseMaxDuration = 450 / RawSignal.Multiply;
   const uint16_t EMOS_LongPulseMinDuration = 600 / RawSignal.Multiply;
   const uint16_t EMOS_LongPulseMaxDuration = 1000 / RawSignal.Multiply;

   uint8_t packet[EMOS_ByteCount];
   boolean found = false;

   // The packets of a train are identical but for the repeat counter: keep the first valid one.
   // Marks are on the odd elements.
   for (int syncIndex = 1; !found && syncIndex + EMOS_PacketPulses <= RawSignal.Number; syncIndex += 2)
   {
      if (!value_between(RawSignal.Pulses[syncIndex], EMOS_SyncMinDuration, EMOS_SyncMaxDuration))
         continue;

      memset(packet, 0, sizeof(packet));
      if (!decode_pwm(packet, EMOS_BitCount, RawSignal.Pulses, RawSignal.Number, syncIndex + 2, EMOS_ShortPulseMinDuration, EMOS_ShortPulseMaxDuration, EMOS_LongPulseMinDuration, EMOS_LongPulseMaxDuration))
         continue;

      if (packet[0] != 0xAA || packet[1] != 0xA5 || packet[2] != 0x83)
         continue;

      uint8_t checksum = 0;
      for (uint8_t i = 0; i < EMOS_ChecksumIndex; i++)
         checksum += packet[i];
      found = (checksum == packet[EMOS_ChecksumIndex]);
   }
   if (!found)
      return false;

   int temperature = ((packet[8] & 0x0F) << 8) | packet[9];
   if (temperature & 0x800)
      temperature -= 0x1000;
   const uint8_t humidity = packet[10];
   if (temperature < -500 || temperature > 700 || humidity > 100)
      return false; // out of the sensor range

   // The clock runs in seconds: same ID, clock and temperature means another part of the same train
   const unsigned long bitstream = ((unsigned long)packet[3] << 24) | ((unsigned long)packet[7] << 16) | ((unsigned long)packet[8] << 8) | packet[9];
   if ((SignalHash == SignalHashPrevious) && (RepeatingTimer + 500 >= millis()) && (SignalCRC == bitstream))
      return true; // already reported
   SignalCRC = bitstream;

   const uint8_t channel = ((packet[8] >> 4) & 0x03) + 1;
   const boolean batteryOk = (packet[12] & 0x04) == 0;

   display_Header();
   display_Name(PSTR("Emos"));
   display_IDn(((unsigned long)packet[3] << 8) | channel, 4);
   display_TEMP(temperature < 0 ? (unsigned int)(-temperature) | 0x8000 : (unsigned int)temperature);
   display_HUM(humidity);
   display_BAT(batteryOk);
   if ((packet[4] >> 6) == 2)
   {
      display_WINDIR(packet[12] >> 4);
      display_WINSP(((unsigned long)packet[11] * EMOS_WIND_STEP + 50) / 100);
   }
   display_Footer();

   RawSignal.Repeats = true; // suppress repeats of the same RF packet
   RawSignal.Number = 0;
   return true;
}
#endif // PLUGIN_052

#ifdef PLUGIN_TX_052
#include "../2_Signal.h"
#include "../4_Display.h"

// Sends the packet of an outdoor sensor, so that a weather station can show values from elsewhere.
// Same fields as the received line; a station that already
// follows a real sensor only listens around the packet of that sensor: start sending about 1 second before
// that packet is reported.
// 10;Emos;ID=5a02;TEMP=004a;HUM=81;BAT=OK;   // sensor 5a on channel 2, 7.4 degrees
// 10;Emos;ID=5a02;TEMP=807b;HUM=45;BAT=LOW;  // -12.3 degrees, low battery
// 10;Emos;ID=5a02;TEMP=004a;HUM=81;BAT=OK;WINDIR=004;WINSP=0213;  // E6016, east wind, 53.1 km/h
// With the wind the packet is the one of an E6016, whose clock comes from DCF77: a station that trusts it
// may take the free-running clock below.
boolean PluginTX_052(byte function, const char *string)
{
   const uint8_t EMOS_TX_ByteCount = 15;
   const uint8_t EMOS_TX_ChecksumIndex = 13;
   const byte EMOS_TX_Repeats = 5; // on top of the first packet

   uint16_t id = 0;
   uint16_t temperature = 0;
   unsigned long humidity = 0;
   boolean batteryOk = true;
   boolean hasWind = false;
   unsigned long windDirection = 0;
   uint16_t windSpeed = 0;

   retrieve_Init();
   if (!retrieve_Name("10"))
      return false;
   if (!retrieve_Name("Emos"))
      return false;
   if (!retrieve_word(id, "ID="))
      return false;
   if (!retrieve_word(temperature, "TEMP="))
      return false;
   if (!retrieve_decimalNumber(humidity, 3, "HUM="))
      return false;
   if (retrieve_Name("BAT=LOW"))
      batteryOk = false;
   else if (!retrieve_Name("BAT=OK"))
      return false;
   if (!retrieve_End())
   {
      if (!retrieve_decimalNumber(windDirection, 3, "WINDIR="))
         return false;
      if (!retrieve_word(windSpeed, "WINSP="))
         return false;
      if (!retrieve_End())
         return false;
      hasWind = true;
   }

   const uint8_t channel = id & 0xFF;
   const boolean negative = (temperature & 0x8000) != 0;
   temperature &= 0x7FFF;
   if (channel < 1 || channel > 3 || temperature > (negative ? 500 : 700) || humidity > 100)
      return false;
   const unsigned long windRaw = ((unsigned long)windSpeed * 100 + EMOS_WIND_STEP / 2) / EMOS_WIND_STEP;
   if (windDirection > 15 || windRaw > 255)
      return false;
   if (negative)
      temperature = (0x1000 - temperature) & 0x0FFF;

   // Free-running clock from 2015-01-01, as in the sensors without a radio clock
   const unsigned long uptime = (millis() / 1000) % 86400UL;
   const unsigned long clock = (15UL << 26) | (1UL << 22) | (1UL << 17) | ((uptime / 3600) << 12) | (((uptime / 60) % 60) << 6) | (uptime % 60);

   uint8_t packet[EMOS_TX_ByteCount] = {0xAA, 0xA5, 0x83, (uint8_t)(id >> 8),
                                        (uint8_t)((hasWind ? 0x80 : 0x00) | (clock >> 26)), (uint8_t)(clock >> 18), (uint8_t)(clock >> 10), (uint8_t)(clock >> 2),
                                        (uint8_t)(((clock & 0x03) << 6) | ((channel - 1) << 4) | (temperature >> 8)), (uint8_t)temperature,
                                        (uint8_t)humidity, (uint8_t)windRaw, (uint8_t)((windDirection << 4) | (batteryOk ? 0x00 : 0x04)), 0, 0};
   for (uint8_t i = 0; i < EMOS_TX_ChecksumIndex; i++)
      packet[EMOS_TX_ChecksumIndex] += packet[i];

   // The receiver is off while sending: its buffer is free
   RawSignal.Multiply = 1;
   RawSignal.Repeats = EMOS_TX_Repeats;
   RawSignal.Delay = 0;
   int pulseIndex = 1;
   RawSignal.Pulses[pulseIndex++] = 1836;
   RawSignal.Pulses[pulseIndex++] = 281;
   for (uint8_t i = 0; i < EMOS_TX_ByteCount; i++)
   {
      for (uint8_t mask = 0x80; mask != 0; mask >>= 1)
      {
         const boolean one = (packet[i] & mask) != 0;
         RawSignal.Pulses[pulseIndex++] = one ? 787 : 266;
         RawSignal.Pulses[pulseIndex++] = one ? 281 : 804;
      }
   }
   RawSignal.Number = pulseIndex - 1;
   RawSendRF(&RawSignal);
   RawSignal.Number = 0;
   return true;
}
#endif // PLUGIN_TX_052
