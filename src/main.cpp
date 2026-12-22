// Bootstrap: init the app, then run it.

#include <Arduino.h>

#include "AppDefault.h"
#include "app/App.h"
#include "app/AppConsole.h"

void setup()
{
  Serial.begin(APP_SERIAL_BAUD);
  delay(200);
  Serial.printf("\nIndoor AQI node %s\n", APP_FW_VERSION);

  app_err_t err = app_init();
  if (err != APP_OK)
    Serial.printf("app_init returned %d, continuing\n", err);

  console_help();
}

void loop()
{
  app_run();
  delay(APP_LOOP_DELAY_MS);
}
