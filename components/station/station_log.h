#pragma once

// One syslog line from anywhere in the device glue (the web server reports OTA
// results through it). severity is a SYSLOG_* value; msg is key="value" pairs.
void station_log_event(int severity, const char *msgid, const char *msg);
