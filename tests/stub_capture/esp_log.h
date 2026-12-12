#pragma once
void sim_log(char level, const char *fmt, ...);
#define ESP_LOGI(tag, ...) ((void)(tag), sim_log('I', __VA_ARGS__))
#define ESP_LOGW(tag, ...) ((void)(tag), sim_log('W', __VA_ARGS__))
