#include "figos.h"

extern const fig_app_t ACTIVITY_APP;
extern const fig_app_t CONTROLLER_APP;
extern const fig_app_t FLASHLIGHT_APP;
extern const fig_app_t HEART_APP;
extern const fig_app_t LAMP_APP;
extern const fig_app_t LEVEL_APP;
extern const fig_app_t NOTES_APP;
extern const fig_app_t ORBIT_APP;
extern const fig_app_t OXYGEN_APP;
extern const fig_app_t PLAYGROUND_APP;
extern const fig_app_t POMODORO_APP;
extern const fig_app_t TILES_APP;
extern const fig_app_t TILTMAZE_APP;
extern const fig_app_t TIMER_APP;
extern const fig_app_t WEATHER_APP;

void app_main(void)
{
    fig_app_register(&ACTIVITY_APP);
    fig_app_register(&CONTROLLER_APP);
    fig_app_register(&FLASHLIGHT_APP);
    fig_app_register(&HEART_APP);
    fig_app_register(&LAMP_APP);
    fig_app_register(&LEVEL_APP);
    fig_app_register(&NOTES_APP);
    fig_app_register(&ORBIT_APP);
    fig_app_register(&OXYGEN_APP);
    fig_app_register(&PLAYGROUND_APP);
    fig_app_register(&POMODORO_APP);
    fig_app_register(&TILES_APP);
    fig_app_register(&TILTMAZE_APP);
    fig_app_register(&TIMER_APP);
    fig_app_register(&WEATHER_APP);
    fig_run();
}
