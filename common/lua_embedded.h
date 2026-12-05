#ifndef LUA_EMBEDDED_H
#define LUA_EMBEDDED_H

#include <stdint.h>

/**
 * Initialize our embedded lua interpreter
 *
 * @param script The main script that this lua interpreter rusn
 */
int emblua_init(const char* script);

/**
 * Re-initialize our embedded lua interpreter - reloads the script
 * and starts from the begining
 */
int emblua_reinit();

/**
 * tell our embedded lua interpreter that there is an incoming event from
 * the LCC bus.
 */
int emblua_incoming_event(uint64_t event_id);

#endif
