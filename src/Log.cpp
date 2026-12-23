#include <Arduino.h>
#include "settings.h"

#include "Log.h"

#include "LogRingBuffer.h"
#include "MemX.h"

static LogRingBuffer *Log_RingBuffer = NULL;

// LogRingBuffer has no locking, but it is written by tasks on both cores and read by the web server: two
// tasks at the end of the buffer could write past it, into the heap. If the lock can't be taken in time,
// the message only goes to the serial console.
static SemaphoreHandle_t Log_Mutex = NULL;
static bool Log_Lock(void) {
	return xSemaphoreTake(Log_Mutex, pdMS_TO_TICKS(20)) == pdTRUE;
}

void Log_Init(void) {
	Serial.begin(115200);
	Log_RingBuffer = new LogRingBuffer();
	Log_Mutex = xSemaphoreCreateMutex();
}

String getLoglevel(const uint8_t logLevel) {
	switch (logLevel) {
		case LOGLEVEL_ERROR:
			return "E";
		case LOGLEVEL_NOTICE:
			return "N";
		case LOGLEVEL_INFO:
			return "I";
		case LOGLEVEL_DEBUG:
			return "D";
		default:
			return " ";
	}
}

/* Wrapper-function for serial-logging (with newline)
   _logBuffer: char* to log
   _minLogLevel: loglevel configured for this message.
   If (SERIAL_LOGLEVEL <= _minLogLevel) message will be logged
*/
void Log_Println(const char *_logBuffer, const uint8_t _minLogLevel) {
	if (SERIAL_LOGLEVEL >= _minLogLevel) {
		uint32_t ctime = millis();
		const String sLogLevel = getLoglevel(_minLogLevel);
		Serial.printf("%s [%" PRIu32 "] ", sLogLevel.c_str(), ctime);
		Serial.println(_logBuffer);
		if (Log_Lock()) {
			Log_RingBuffer->printf("%s [%" PRIu32 "] ", sLogLevel.c_str(), ctime);
			Log_RingBuffer->println(_logBuffer);
			xSemaphoreGive(Log_Mutex);
		}
	}
}

/* Wrapper-function for serial-logging (without newline) */
void Log_Print(const char *_logBuffer, const uint8_t _minLogLevel, bool printTimestamp) {
	if (SERIAL_LOGLEVEL >= _minLogLevel) {
		const uint32_t ctime = millis();
		const String sLogLevel = getLoglevel(_minLogLevel);
		if (printTimestamp) {
			Serial.printf("%s [%" PRIu32 "] ", sLogLevel.c_str(), ctime);
		}
		Serial.print(_logBuffer);
		if (Log_Lock()) {
			if (printTimestamp) {
				Log_RingBuffer->printf("%s [%" PRIu32 "] ", sLogLevel.c_str(), ctime);
			}
			Log_RingBuffer->print(_logBuffer);
			xSemaphoreGive(Log_Mutex);
		}
	}
}

int Log_Printf(const uint8_t _minLogLevel, const char *format, ...) {
	char loc_buf[201]; // Allow a maximum buffer of 200 characters in a single log message

	int len;
	va_list arg;
	va_start(arg, format);

	// use the local buffer and trunctate string if it's larger
	len = vsnprintf(loc_buf, sizeof(loc_buf), format, arg);

	Log_Print(loc_buf, _minLogLevel, true);
	if (len > sizeof(loc_buf) - 1) {
		// long string was trunctated
		Log_Print("...", _minLogLevel, false);
	}
	Log_Print("\n", _minLogLevel, false);

	va_end(arg);

	return std::min<int>(len, sizeof(loc_buf) - 1);
}

String Log_GetRingBuffer(void) {
	String logString;
	if (Log_Lock()) {
		logString = Log_RingBuffer->get();
		xSemaphoreGive(Log_Mutex);
	}
	return logString;
}
