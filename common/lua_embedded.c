#include "lua_embedded.h"
#include "lua_embedded_lcc.h"

#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
#include <stdlib.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <lcc.h>

K_HEAP_DEFINE(lua_heap, 1024 * 14);

LOG_MODULE_REGISTER(lua, LOG_LEVEL_DBG);

enum msgq_param_type{
	INCOMING_EVENT_ID = 0,
	PERIODIC_TIMER = 1,
	REINIT_LUA = 2,
};

struct lua_msgq_param{
	enum msgq_param_type param_type;
	union{
		uint64_t event_id;
	};
};

static lua_State* L = NULL;
static struct k_work_q lua_workq;
static K_THREAD_STACK_DEFINE(lua_workq_stack, 4096);
static const char* lua_script = NULL;
K_MSGQ_DEFINE(lua_msgq, sizeof(struct lua_msgq_param), 24, sizeof(struct lua_msgq_param));
static void emblua_work(struct k_work* work);
static K_WORK_DEFINE(emblua_work_item, emblua_work);

static const char* test_script = "\
function incoming_event(evt) \
	print(evt)\
	local compare = lcc.compare_events(evt, \"01.01.02.00.00.ff.00.08\")\
	print(\"is switch 1 rev? \" .. tostring(compare))\
	local compare2 = lcc.compare_events(evt, \"01.01.02.00.00.ff.00.09\")\
	print(\"is switch 1 norm? \" .. tostring(compare2))\
end";


static void emblua_do_init();

static void emblua_call_incoming_event(uint64_t event_id){
	int type;
	char event_id_string[32];

	if(lcc_event_id_to_dotted_format(event_id, event_id_string, sizeof(event_id_string)) < 0){
		return;
	}

	type = lua_getglobal(L, "incoming_event");
	if(type == LUA_TFUNCTION){
		lua_pushstring(L, event_id_string);
		lua_call(L, 1, 0);
	}else{
		lua_remove(L, -1);
	}
}

static void emblua_work(struct k_work* work){
	struct lua_msgq_param param;

	while(k_msgq_get(&lua_msgq, &param, K_NO_WAIT) == 0){
		LOG_DBG("got msgq param %d", param.param_type);
		if(param.param_type == INCOMING_EVENT_ID){
			emblua_call_incoming_event(param.event_id);
		}else if(param.param_type == PERIODIC_TIMER){
		}else if(param.param_type == REINIT_LUA){
			emblua_do_init();
		}
	}
}

static void *emblua_alloc (void *ud, void *ptr, size_t osize,
			size_t nsize) {
	(void)ud;  (void)osize;  /* not used */
	if (nsize == 0) {
		k_heap_free(&lua_heap, ptr);
		return NULL;
	} else{
		void* ret = k_heap_realloc(&lua_heap, ptr, nsize, K_NO_WAIT);
		return ret;
	}
}

static int emblua_custom_print(lua_State *L){
	int type = lua_type(L, 1);

	switch(type){
	case LUA_TNIL:
		LOG_INF("nil");
		break;
	case LUA_TSTRING: {
		size_t len = 0;
		const char* text = luaL_checklstring(L, 1, &len);
		if(text){
			LOG_INF("%s", text);
		}
		}
		break;
	case LUA_TNUMBER:
		LOG_INF("%d", (int)lua_tonumber(L, 1));
		break;
	default:
		LOG_INF("(unable to print)");
	}

	return 0;
}

static int emblua_panic(lua_State *L){
	const char *msg = lua_tostring(L, -1);
	LOG_ERR("lua panic! %s", msg);

	return 0;
}

static int emblua_tostring (lua_State *L) {
	luaL_checkany(L, 1);
	luaL_tolstring(L, 1, NULL);
	return 1;
}

static const luaL_Reg loadedlibs[] = {
	{"lcc", open_lcc},
	{NULL, NULL},
};

static void emblua_load_libraries(lua_State* L){
	const luaL_Reg *lib;
	/* "require" functions from 'loadedlibs' and set results to global table */
	for (lib = loadedlibs; lib->func; lib++) {
		luaL_requiref(L, lib->name, lib->func, 1);
		lua_pop(L, 1);  /* remove lib */
	}


	// Don't load all of the libraries: only load a few key functions
	lua_pushcfunction(L, emblua_custom_print);
	lua_setglobal(L, "print");
	lua_pushcfunction(L, emblua_tostring);
	lua_setglobal(L, "tostring");
}

static void emblua_do_init(){
	if(L){
		lua_close(L);
	}

	L = lua_newstate(emblua_alloc, NULL, 0);
	if(L == NULL){
		LOG_ERR("Unable to allocate new LUA state\n");
		return;
	}

	// Register our global libraries
	emblua_load_libraries(L);

	// Custom panic function so we can know when this happens
	lua_atpanic(L, emblua_panic);

	// Load and run the script
	if(luaL_dostring(L, lua_script)){
		LOG_ERR("Unable to run lua script: %s",
			lua_tostring(L, -1));
	}

	// reclaim some memory
	lua_gc(L, LUA_GCCOLLECT, 0);
}

int emblua_init(const char* script){
	if(L){
		LOG_ERR("LUA state already initialized\n");
		return -1;
	}

	lua_script = script;
	lua_script = test_script;

	// Start our lua workqueue at a low priority
	k_work_queue_init(&lua_workq);
	k_work_queue_start(&lua_workq, lua_workq_stack, K_THREAD_STACK_SIZEOF(lua_workq_stack), 12, NULL);

	return emblua_reinit();
}

int emblua_reinit(){
	struct lua_msgq_param param;
	int ret;

	param.param_type = REINIT_LUA;

	ret = k_msgq_put(&lua_msgq, &param, K_NO_WAIT);
	if(ret < 0){
		return ret;
	}

	ret = k_work_submit_to_queue(&lua_workq, &emblua_work_item);
	if(ret < 0){
		return ret;
	}

	return 0;
}

int emblua_incoming_event(uint64_t event_id){
	struct lua_msgq_param param;
	int ret;

	param.param_type = INCOMING_EVENT_ID;
	param.event_id = event_id;

	ret = k_msgq_put(&lua_msgq, &param, K_NO_WAIT);
	if(ret < 0){
		return ret;
	}

	ret = k_work_submit_to_queue(&lua_workq, &emblua_work_item);
	if(ret < 0){
		return ret;
	}

	return 0;
}
