#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
#include <lcc.h>

#include "lua_embedded_lcc.h"

static int lualcc_request_current_event_state(lua_State* L){
	int type = lua_type(L, 1);
	if(type == LUA_TSTRING){
		printf("request current state of %s\n", luaL_checklstring(L, 1, NULL));
	}

	return 0;
}

static int lualcc_compare_events(lua_State* L){
	int num_args = lua_gettop(L);
	const char* incoming_event;
	uint64_t value1 = 0;
	uint64_t value2 = 0;
	int type;

	if(num_args != 2){
		goto err_out;
	}


	type = lua_type(L, 1);
	if(type != LUA_TSTRING){
		goto err_out;
	}

	incoming_event = luaL_checklstring(L, 1, NULL);
	if(incoming_event == NULL){
		goto err_out;
	}

	// convert string to LCC event ID
	if(lcc_dotted_format_to_event_id(incoming_event, &value1) != 0){
		goto err_out;
	}

	type = lua_type(L, 2);
	if(type != LUA_TSTRING){
		goto err_out;
	}

	incoming_event = luaL_checklstring(L, 2, NULL);
	if(incoming_event == NULL){
		goto err_out;
	}

	// convert string to LCC event ID
	if(lcc_dotted_format_to_event_id(incoming_event, &value2) != 0){
		goto err_out;
	}

	if(value1 == value2){
		lua_pushboolean(L, 1);
	}else{
		lua_pushboolean(L, 0);
	}

	return 1;

err_out:
	lua_pushnil(L);
	return 1;
}

// C function: send_event(const char* event_id)
static int lualcc_send_event(lua_State* L){
	return 0;
}

static const luaL_Reg lcclib[] = {
	{"request_current_event_state", lualcc_request_current_event_state},
	{"compare_events", lualcc_compare_events},
	{"send_event", lualcc_send_event},
};

int open_lcc(lua_State *L) {
	luaL_newlib(L, lcclib);
	return 1;
}
