void set_up_reset();

void identify();

void play_startup_pattern();
void stop_startup_pattern();

void cycle_rgb();
void set_led_red();
void set_led_green();
void set_led_blue();
void set_led_orange();

void turn_off_led();

// status LEDs (handoff 5.6). call after stop_startup_pattern(): from then on only LEDTask
// drives the strip.
void start_led_status();
