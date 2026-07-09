/* winshim.c -- shim windowing port for JNetHack 3.6.7 WASM builds.
 *
 * Backport of NetHack 5.0's win/shim/winshim.c (Copyright (c) Adam
 * Powers, 2020) to the 3.6.7 windowport API.  Every windowing call is
 * forwarded to a JavaScript callback registered at run time with
 * shim_graphics_set_callback(); under emscripten the callback goes
 * through Asyncify so the (never-returning) moveloop can suspend while
 * JS awaits user input.
 *
 * Differences from the 5.0 original, due to the 3.6.7 API and to
 * jnethack's Japanese text handling:
 *  - print_glyph has no glyph_info; mapglyph() is called here and the
 *    derived char/color/special flags are passed to JS as plain ints.
 *  - Strings cross the boundary as internal-code (EUC-JP) byte
 *    sequences; the JS-side getPointerValue helper installed by
 *    js_helpers_init() decodes them with TextDecoder("euc-jp").
 *    Strings written back by JS (getlin, getmsghistory, plname) are
 *    UTF-8 and get converted to the internal code with str2ic(), which
 *    uses the input kcode set by setkcode('U') in unixmain.c.
 *  - start_menu/add_menu/select_menu/status_update keep the 3.6.7
 *    signatures; the JS protocol differs from 5.0 accordingly.
 *
 * Build with -DSHIM_GRAPHICS -DNOTTYGRAPHICS (see sys/wasm/Makefile.wasm).
 */

#include "hack.h"
#include "func_tab.h"
#include "patchlevel.h"
#include "date.h"
#include <string.h>

#ifdef SHIM_GRAPHICS
#include <stdarg.h>
#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

#undef SHIM_DEBUG

#ifdef SHIM_DEBUG
#define debugf printf
#else /* !SHIM_DEBUG */
#define debugf(...)
#endif /* SHIM_DEBUG */

/* Size of the static buffer handed to string-returning callbacks.
 * Must match the write limit in setPointerValue()'s "s" case below. */
#define SHIM_STRBUF_SZ 1024

#ifdef __EMSCRIPTEN__
/************
 * WASM interface
 ************/
static char *shim_callback_name = NULL;

/* The EM_JS definitions must appear before any use: an ordinary forward
 * declaration would make call sites reference a plain (unresolvable)
 * symbol instead of the JS import that EM_JS declares. */

/* convert the C callback to a JavaScript callback */
EM_JS(void, local_callback, (const char *cb_name, const char *shim_name, void *ret_ptr, const char *fmt_str, void *args), {
    // Asyncify.handleAsync() is the more logical choice here; however, the stack unrolling in Asyncify is performed by
    // function call analysis during compilation. Since we are using an indirect callback (cb_name), it can't predict the stack
    // unrolling and it crashes. Thus we use Asyncify.handleSleep() and wakeUp() to make sure that async doesn't break
    // Asyncify. For details, see: https://emscripten.org/docs/porting/asyncify.html#optimizing
    Asyncify.handleSleep(wakeUp => {
        // convert callback arguments to proper JavaScript variadic arguments
        let name = UTF8ToString(shim_name);
        let fmt = UTF8ToString(fmt_str);
        let cbName = UTF8ToString(cb_name);
        // console.log("local_callback:", cbName, fmt, name);

        // get pointer / type conversion helpers
        let getPointerValue = globalThis.nethackGlobal.helpers.getPointerValue;
        let setPointerValue = globalThis.nethackGlobal.helpers.setPointerValue;

        reentryMutexLock(name);

        let argTypes = fmt.split("");
        let retType = argTypes.shift();

        // build array of JavaScript args from WASM parameters
        let jsArgs = [];
        for (let i = 0; i < argTypes.length; i++) {
            let ptr = args + (4*i);
            let val = getArg(name, ptr, argTypes[i]);
            jsArgs.push(val);
        }

        // do the callback
        let userCallback = globalThis[cbName];
        userCallback.call(this, name, ... jsArgs).then((retVal) => {
            // save the return value
            setPointerValue(name, ret_ptr, retType, retVal);
            reentryMutexUnlock();
            try {
                wakeUp();
            } catch (e) {
                // exit() during the Asyncify resume throws ExitStatus (or
                // "unwind"); that is the normal shutdown path.  Anything
                // else is a real error (e.g. a WASM trap caused by bad
                // data written by the callback) -- swallowing it would
                // turn the bug into a silent freeze.
                if (e === "unwind"
                    || (typeof ExitStatus === "function" && e instanceof ExitStatus)) {
                    return;
                }
                console.error(`JNetHack: resuming after '${name}' callback failed:`, e);
                throw e;
            }
        });

        function getArg(name, ptr, type) {
            return (type === "p") ? getValue(ptr, "*") : getPointerValue(name, getValue(ptr, "*"), type);
        }

        function reentryMutexLock(name) {
            globalThis.nethackGlobal = globalThis.nethackGlobal || {};
            if(globalThis.nethackGlobal.shimFunctionRunning) {
                console.error(`'${name}' attempting second call to 'local_callback' before '${globalThis.nethackGlobal.shimFunctionRunning}' has finished, will crash emscripten Asyncify. For details see: emscripten.org/docs/porting/asyncify.html#reentrancy`);
            }
            globalThis.nethackGlobal.shimFunctionRunning = name;
        }

        function reentryMutexUnlock() {
            globalThis.nethackGlobal.shimFunctionRunning = null;
        }
    });
})

/***
 * Helpers
 ***/
EM_JS(void, js_helpers_init, (), {
    globalThis.nethackGlobal = globalThis.nethackGlobal || {};
    globalThis.nethackGlobal.helpers = globalThis.nethackGlobal.helpers || {};

    installHelper(getPointerValue, "getPointerValue");
    installHelper(setPointerValue, "setPointerValue");

    // jnethack strings are internal-code (EUC-JP) byte sequences;
    // decode them on this side of the boundary.  ASCII decodes the
    // same either way, so this is transparent for English text.
    let eucDecoder = null;
    let eucDecoderFailed = false;
    function decodeGameString(ptr) {
        let end = ptr;
        while (HEAPU8[end] !== 0) end++;
        if (eucDecoder === null && !eucDecoderFailed) {
            try {
                eucDecoder = new TextDecoder("euc-jp");
            } catch (e) {
                eucDecoderFailed = true;
                console.error("JNetHack: no euc-jp TextDecoder; Japanese text will be garbled");
            }
        }
        if (eucDecoder)
            return eucDecoder.decode(HEAPU8.subarray(ptr, end));
        return UTF8ToString(ptr);
    }

    // convert 'ptr' to the type indicated by 'type'
    function getPointerValue(name, ptr, type) {
        // console.log("getPointerValue", name, "0x" + ptr.toString(16), type);
        switch(type) {
        case "s": // string
            return decodeGameString(ptr);
        case "p": // pointer
            if(!ptr) return 0; // null pointer
            return getValue(ptr, "*");
        case "c": // char
            return String.fromCharCode(getValue(ptr, "i8"));
        case "b":
            return getValue(ptr, "i8") == 1;
        case "0": /* 2^0 = 1 byte */
            return getValue(ptr, "i8");
        case "1": /* 2^1 = 2 bytes */
            return getValue(ptr, "i16");
        case "2": /* 2^2 = 4 bytes */
        case "i": // integer
        case "n": // number
            return getValue(ptr, "i32");
        case "f": // float
            return getValue(ptr, "float");
        case "d": // double
            return getValue(ptr, "double");
        case "v": // void
            return undefined;
        default:
            throw new TypeError ("unknown type:" + type);
        }
    }

    // sets the return value of the function to the type expected
    // (strings are written as UTF-8; the C side converts to the
    // internal code with str2ic() where it matters)
    function setPointerValue(name, ptr, type, value = 0) {
        // console.log("setPointerValue", name, "0x" + ptr.toString(16), type, value);
        switch (type) {
        case "p":
            setValue(ptr, value, "*");
            break;
        case "s":
            if (value === null || value === undefined)
                value = "";
            if(typeof value !== "string")
                throw new TypeError(`expected ${name} return type to be string`);
            // ptr is a char buffer of at least 1024 bytes: either a
            // global char array or the static buffer handed over by
            // winshim.c (keep in sync with SHIM_STRBUF_SZ)
            stringToUTF8(value, ptr, 1024);
            break;
        case "i":
            if(typeof value !== "number" || !Number.isInteger(value))
                throw new TypeError(`expected ${name} return type to be integer`);
            setValue(ptr, value, "i32");
            break;
        case "1":
            if(typeof value !== "number" || !Number.isInteger(value))
                throw new TypeError(`expected ${name} return type to be integer`);
            setValue(ptr, value, "i16");
            break;
        case "c":
            if(typeof value !== "number" || value < 0 || value > 128)
                throw new TypeError(`expected ${name} return type to be integer representing an ASCII character`);
            setValue(ptr, value, "i8");
            break;
        case "f":
            if(typeof value !== "number" || isFloat(value))
                throw new TypeError(`expected ${name} return type to be float`);
            // XXX: I'm not sure why 'double' works and 'float' doesn't
            setValue(ptr, value, "double");
            break;
        case "d":
            if(typeof value !== "number" || isFloat(value))
                throw new TypeError(`expected ${name} return type to be double`);
            setValue(ptr, value, "double");
            break;
        case "b":
            if (typeof value !== "boolean")
                throw new TypeError(`expected ${name} return type to be boolean`);
            setValue(ptr, value ? 1 : 0, "i8");
            break;
        case "v":
            break;
        default:
            throw new Error("unknown type");
        }

        function isFloat(n){
            return n === +n && n !== (n|0) && !Number.isInteger(n);
        }
    }

    function installHelper(fn, name) {
        name = name || fn.name;
        globalThis.nethackGlobal.helpers[name] = fn;
    }
})

/***
 * Constants
 ***/
#define SET_CONSTANT(scope, name) set_const(scope, #name, name);
EM_JS(void, set_const, (char *scope_str, char *name_str, int num), {
    let scope = UTF8ToString(scope_str);
    let name = UTF8ToString(name_str);

    globalThis.nethackGlobal.constants[scope] = globalThis.nethackGlobal.constants[scope] || {};
    globalThis.nethackGlobal.constants[scope][name] = num;
    globalThis.nethackGlobal.constants[scope][num] = name;
});
#define SET_CONSTANT_STRING(scope, name) set_const_str(scope, #name, name);
EM_JS(void, set_const_str, (char *scope_str, char *name_str, char *input_str), {
    let scope = UTF8ToString(scope_str);
    let name = UTF8ToString(name_str);
    let str = UTF8ToString(input_str);

    globalThis.nethackGlobal.constants[scope] = globalThis.nethackGlobal.constants[scope] || {};
    globalThis.nethackGlobal.constants[scope][name] = str;
});
#define SET_POINTER(name) set_const_ptr(#name, (void *)&name);
EM_JS(void, set_const_ptr, (char *name_str, void* ptr), {
    let name = UTF8ToString(name_str);

    globalThis.nethackGlobal.pointers = globalThis.nethackGlobal.pointers || {};
    globalThis.nethackGlobal.pointers[name] = ptr;
});

void
js_constants_init(void)
{
    EM_ASM({
        globalThis.nethackGlobal = globalThis.nethackGlobal || {};
        globalThis.nethackGlobal.constants = globalThis.nethackGlobal.constants || {};
        globalThis.nethackGlobal.pointers = globalThis.nethackGlobal.pointers || {};
    });

    // create_nhwindow
    SET_CONSTANT("WIN_TYPE", NHW_MESSAGE)
    SET_CONSTANT("WIN_TYPE", NHW_STATUS)
    SET_CONSTANT("WIN_TYPE", NHW_MAP)
    SET_CONSTANT("WIN_TYPE", NHW_MENU)
    SET_CONSTANT("WIN_TYPE", NHW_TEXT)

    // status_update
    SET_CONSTANT("STATUS_FIELD", BL_CHARACTERISTICS)
    SET_CONSTANT("STATUS_FIELD", BL_RESET)
    SET_CONSTANT("STATUS_FIELD", BL_FLUSH)
    SET_CONSTANT("STATUS_FIELD", BL_TITLE)
    SET_CONSTANT("STATUS_FIELD", BL_STR)
    SET_CONSTANT("STATUS_FIELD", BL_DX)
    SET_CONSTANT("STATUS_FIELD", BL_CO)
    SET_CONSTANT("STATUS_FIELD", BL_IN)
    SET_CONSTANT("STATUS_FIELD", BL_WI)
    SET_CONSTANT("STATUS_FIELD", BL_CH)
    SET_CONSTANT("STATUS_FIELD", BL_ALIGN)
    SET_CONSTANT("STATUS_FIELD", BL_SCORE)
    SET_CONSTANT("STATUS_FIELD", BL_CAP)
    SET_CONSTANT("STATUS_FIELD", BL_GOLD)
    SET_CONSTANT("STATUS_FIELD", BL_ENE)
    SET_CONSTANT("STATUS_FIELD", BL_ENEMAX)
    SET_CONSTANT("STATUS_FIELD", BL_XP)
    SET_CONSTANT("STATUS_FIELD", BL_AC)
    SET_CONSTANT("STATUS_FIELD", BL_HD)
    SET_CONSTANT("STATUS_FIELD", BL_TIME)
    SET_CONSTANT("STATUS_FIELD", BL_HUNGER)
    SET_CONSTANT("STATUS_FIELD", BL_HP)
    SET_CONSTANT("STATUS_FIELD", BL_HPMAX)
    SET_CONSTANT("STATUS_FIELD", BL_LEVELDESC)
    SET_CONSTANT("STATUS_FIELD", BL_EXP)
    SET_CONSTANT("STATUS_FIELD", BL_CONDITION)
    SET_CONSTANT("STATUS_FIELD", MAXBLSTATS)

    // text attributes
    SET_CONSTANT("ATTR", ATR_NONE);
    SET_CONSTANT("ATTR", ATR_BOLD);
    SET_CONSTANT("ATTR", ATR_DIM);
    SET_CONSTANT("ATTR", ATR_ULINE);
    SET_CONSTANT("ATTR", ATR_BLINK);
    SET_CONSTANT("ATTR", ATR_INVERSE);
    SET_CONSTANT("ATTR", ATR_URGENT);
    SET_CONSTANT("ATTR", ATR_NOHISTORY);

    // conditions (3.6.7 has 13 status condition mask bits)
    SET_CONSTANT("CONDITION", BL_MASK_STONE);
    SET_CONSTANT("CONDITION", BL_MASK_SLIME);
    SET_CONSTANT("CONDITION", BL_MASK_STRNGL);
    SET_CONSTANT("CONDITION", BL_MASK_FOODPOIS);
    SET_CONSTANT("CONDITION", BL_MASK_TERMILL);
    SET_CONSTANT("CONDITION", BL_MASK_BLIND);
    SET_CONSTANT("CONDITION", BL_MASK_DEAF);
    SET_CONSTANT("CONDITION", BL_MASK_STUN);
    SET_CONSTANT("CONDITION", BL_MASK_CONF);
    SET_CONSTANT("CONDITION", BL_MASK_HALLU);
    SET_CONSTANT("CONDITION", BL_MASK_LEV);
    SET_CONSTANT("CONDITION", BL_MASK_FLY);
    SET_CONSTANT("CONDITION", BL_MASK_RIDE);

    SET_CONSTANT("BL_MASK", BL_MASK_STONE);
    SET_CONSTANT("BL_MASK", BL_MASK_SLIME);
    SET_CONSTANT("BL_MASK", BL_MASK_STRNGL);
    SET_CONSTANT("BL_MASK", BL_MASK_FOODPOIS);
    SET_CONSTANT("BL_MASK", BL_MASK_TERMILL);
    SET_CONSTANT("BL_MASK", BL_MASK_BLIND);
    SET_CONSTANT("BL_MASK", BL_MASK_DEAF);
    SET_CONSTANT("BL_MASK", BL_MASK_STUN);
    SET_CONSTANT("BL_MASK", BL_MASK_CONF);
    SET_CONSTANT("BL_MASK", BL_MASK_HALLU);
    SET_CONSTANT("BL_MASK", BL_MASK_LEV);
    SET_CONSTANT("BL_MASK", BL_MASK_FLY);
    SET_CONSTANT("BL_MASK", BL_MASK_RIDE);

    // menu
    SET_CONSTANT("MENU_SELECT", PICK_NONE);
    SET_CONSTANT("MENU_SELECT", PICK_ONE);
    SET_CONSTANT("MENU_SELECT", PICK_ANY);

    // copyright
    SET_CONSTANT_STRING("COPYRIGHT", COPYRIGHT_BANNER_A);
    SET_CONSTANT_STRING("COPYRIGHT", COPYRIGHT_BANNER_B);
    set_const_str("COPYRIGHT", "COPYRIGHT_BANNER_C", (char *) COPYRIGHT_BANNER_C);
    SET_CONSTANT_STRING("COPYRIGHT", COPYRIGHT_BANNER_D);

    // glyphs (3.6.7 set: no PILETOP/UNEXPLORED/NOTHING offsets)
    SET_CONSTANT("GLYPH", GLYPH_MON_OFF);
    SET_CONSTANT("GLYPH", GLYPH_PET_OFF);
    SET_CONSTANT("GLYPH", GLYPH_INVIS_OFF);
    SET_CONSTANT("GLYPH", GLYPH_DETECT_OFF);
    SET_CONSTANT("GLYPH", GLYPH_BODY_OFF);
    SET_CONSTANT("GLYPH", GLYPH_RIDDEN_OFF);
    SET_CONSTANT("GLYPH", GLYPH_OBJ_OFF);
    SET_CONSTANT("GLYPH", GLYPH_CMAP_OFF);
    SET_CONSTANT("GLYPH", GLYPH_EXPLODE_OFF);
    SET_CONSTANT("GLYPH", GLYPH_ZAP_OFF);
    SET_CONSTANT("GLYPH", GLYPH_SWALLOW_OFF);
    SET_CONSTANT("GLYPH", GLYPH_WARNING_OFF);
    SET_CONSTANT("GLYPH", GLYPH_STATUE_OFF);
    SET_CONSTANT("GLYPH", MAX_GLYPH);
    SET_CONSTANT("GLYPH", NO_GLYPH);
    SET_CONSTANT("GLYPH", GLYPH_INVISIBLE);

    // colors
    SET_CONSTANT("COLORS", CLR_BLACK);
    SET_CONSTANT("COLORS", CLR_RED);
    SET_CONSTANT("COLORS", CLR_GREEN);
    SET_CONSTANT("COLORS", CLR_BROWN);
    SET_CONSTANT("COLORS", CLR_BLUE);
    SET_CONSTANT("COLORS", CLR_MAGENTA);
    SET_CONSTANT("COLORS", CLR_CYAN);
    SET_CONSTANT("COLORS", CLR_GRAY);
    SET_CONSTANT("COLORS", NO_COLOR);
    SET_CONSTANT("COLORS", CLR_ORANGE);
    SET_CONSTANT("COLORS", CLR_BRIGHT_GREEN);
    SET_CONSTANT("COLORS", CLR_YELLOW);
    SET_CONSTANT("COLORS", CLR_BRIGHT_BLUE);
    SET_CONSTANT("COLORS", CLR_BRIGHT_MAGENTA);
    SET_CONSTANT("COLORS", CLR_BRIGHT_CYAN);
    SET_CONSTANT("COLORS", CLR_WHITE);
    SET_CONSTANT("COLORS", CLR_MAX);

    // status hilite attributes
    SET_CONSTANT("HL", HL_UNDEF);
    SET_CONSTANT("HL", HL_NONE);
    SET_CONSTANT("HL", HL_BOLD);
    SET_CONSTANT("HL", HL_DIM);
    SET_CONSTANT("HL", HL_ULINE);
    SET_CONSTANT("HL", HL_BLINK);
    SET_CONSTANT("HL", HL_INVERSE);

    // mapglyph special flags (passed in shim_print_glyph's last arg)
    SET_CONSTANT("MG", MG_CORPSE);
    SET_CONSTANT("MG", MG_INVIS);
    SET_CONSTANT("MG", MG_DETECT);
    SET_CONSTANT("MG", MG_PET);
    SET_CONSTANT("MG", MG_RIDDEN);
    SET_CONSTANT("MG", MG_STATUE);
    SET_CONSTANT("MG", MG_OBJPILE);
    SET_CONSTANT("MG", MG_BW_LAVA);

    SET_POINTER(extcmdlist);

    /* roles/races/genders/alignments */
    SET_POINTER(roles);
    SET_POINTER(races);
    SET_POINTER(genders);
    SET_POINTER(aligns);
}

/***
 * Globals
 ***/
#define CREATE_GLOBAL(var, type) create_global(#var, (void *)&var, type);

EM_JS(void, create_global, (char *name_str, void *ptr, char *type_str), {
    let name = UTF8ToString(name_str);
    let type = UTF8ToString(type_str);

    // get helpers
    let getPointerValue = globalThis.nethackGlobal.helpers.getPointerValue;
    let setPointerValue = globalThis.nethackGlobal.helpers.setPointerValue;

    let { obj, prop } = createPath(globalThis.nethackGlobal.globals, name);

    // setters / getters with bound pointers
    Object.defineProperty(obj, prop, {
        get: getPointerValue.bind(null, name, ptr, type),
        set: setPointerValue.bind(null, name, ptr, type),
        configurable: true,
        enumerable: true
    });

    function createPath(obj, path) {
        path = path.split(".");
        let i;
        for (i = 0; i < path.length - 1; i++) {
            if (obj[path[i]] === undefined) {
                obj[path[i]] = {};
            }
            obj = obj[path[i]];
        }

        return { obj, prop: path[i] };
    }
})

void
js_globals_init(void)
{
    EM_ASM({
        globalThis.nethackGlobal = globalThis.nethackGlobal || {};
        globalThis.nethackGlobal.globals = globalThis.nethackGlobal.globals || {};
    });

    /* globals */
    CREATE_GLOBAL(plname, "s");

    /* window globals */
    CREATE_GLOBAL(WIN_MAP, "i");
    CREATE_GLOBAL(WIN_MESSAGE, "i");
    CREATE_GLOBAL(WIN_INVEN, "i");
    CREATE_GLOBAL(WIN_STATUS, "i");

    /* instance flags */
    CREATE_GLOBAL(iflags.window_inited, "b");
    CREATE_GLOBAL(iflags.wc_hilite_pet, "b");
    CREATE_GLOBAL(iflags.hilite_pile, "b");

    /* flags */
    CREATE_GLOBAL(flags.initrole, "i");
    CREATE_GLOBAL(flags.initrace, "i");
    CREATE_GLOBAL(flags.initgend, "i");
    CREATE_GLOBAL(flags.initalign, "i");
    CREATE_GLOBAL(flags.showexp, "b");
    CREATE_GLOBAL(flags.time, "b");
}

/* shim_graphics_set_callback is the primary interface to shim graphics:
 * call this function (from JS, before main()) with the name of a global
 * async JS function and it will receive all the windowing calls. */
EMSCRIPTEN_KEEPALIVE void shim_graphics_set_callback(char *cbName);

EMSCRIPTEN_KEEPALIVE void
shim_graphics_set_callback(char *cbName)
{
    static boolean js_inited = FALSE;

    if (!js_inited) {
        js_helpers_init();
        js_constants_init();
        js_globals_init();
        js_inited = TRUE;
    }
    if (shim_callback_name != NULL)
        free(shim_callback_name);
    if (cbName && strlen(cbName) > 0) {
        debugf("setting shim_callback_name: %s\n", cbName);
        shim_callback_name = strdup(cbName);
    } else {
        debugf("un-setting shim_callback_name\n");
        shim_callback_name = NULL;
    }
}

/* A2P = Argument to Pointer */
#define A2P &
/* P2V = Pointer to Void */
#define P2V (void *)
#define DECLCB(ret_type, name, fn_args, fmt, ...) \
ret_type name fn_args; \
\
ret_type name fn_args { \
    void *args[] = { __VA_ARGS__ }; \
    ret_type ret = (ret_type) 0; \
    debugf("SHIM GRAPHICS: " #name "\n"); \
    if (!shim_callback_name) return ret; \
    local_callback(shim_callback_name, #name, (void *)&ret, fmt, args); \
    debugf("SHIM GRAPHICS: " #name " done.\n"); \
    return ret; \
}

#define VDECLCB(name, fn_args, fmt, ...) \
void name fn_args; \
\
void name fn_args { \
    void *args[] = { __VA_ARGS__ }; \
    debugf("SHIM GRAPHICS: " #name "\n"); \
    if (!shim_callback_name) return; \
    local_callback(shim_callback_name, #name, NULL, fmt, args); \
    debugf("SHIM GRAPHICS: " #name " done.\n"); \
}

/* String-returning callbacks must not use DECLCB: it would pass the
 * address of a 4-byte `char *ret` local as ret_ptr, and the JS side
 * writes the string bytes themselves (up to SHIM_STRBUF_SZ) through
 * that pointer, smashing the stack.  Hand it a persistent buffer
 * instead, and return NULL for an empty result so callers that
 * iterate until NULL (e.g. getmsghistory) still terminate. */
#define SDECLCB(name, fn_args, fmt, ...) \
char *name fn_args; \
\
char *name fn_args { \
    void *args[] = { __VA_ARGS__ }; \
    static char retbuf[SHIM_STRBUF_SZ]; \
    retbuf[0] = '\0'; \
    debugf("SHIM GRAPHICS: " #name "\n"); \
    if (!shim_callback_name) return NULL; \
    local_callback(shim_callback_name, #name, (void *)retbuf, fmt, args); \
    debugf("SHIM GRAPHICS: " #name " done.\n"); \
    return retbuf[0] ? retbuf : NULL; \
}

#else /* !__EMSCRIPTEN__ */

/************
 * libnethack.a interface
 ************/
typedef void (*shim_callback_t)(const char *name, void *ret_ptr,
                                const char *fmt, ...);
static shim_callback_t shim_graphics_callback = NULL;
void shim_graphics_set_callback(shim_callback_t cb);

void
shim_graphics_set_callback(shim_callback_t cb)
{
    shim_graphics_callback = cb;
}

#define A2P
#define P2V
#define DECLCB(ret_type, name, fn_args, fmt, ...) \
ret_type name fn_args;\
\
ret_type name fn_args { \
    ret_type ret = (ret_type) 0; \
    debugf("SHIM GRAPHICS: " #name "\n"); \
    if (!shim_graphics_callback) return ret; \
    shim_graphics_callback(#name, (void *)&ret, fmt, ## __VA_ARGS__); \
    debugf("SHIM GRAPHICS: " #name " done.\n"); \
    return ret; \
}

#define VDECLCB(name, fn_args, fmt, ...) \
void name fn_args;\
\
void name fn_args { \
    debugf("SHIM GRAPHICS: " #name "\n"); \
    if (!shim_graphics_callback) return; \
    shim_graphics_callback(#name, NULL, fmt, ## __VA_ARGS__); \
    debugf("SHIM GRAPHICS: " #name " done.\n"); \
}

/* see the __EMSCRIPTEN__ variant for why string returns need a buffer */
#define SDECLCB(name, fn_args, fmt, ...) \
char *name fn_args;\
\
char *name fn_args { \
    static char retbuf[SHIM_STRBUF_SZ]; \
    retbuf[0] = '\0'; \
    debugf("SHIM GRAPHICS: " #name "\n"); \
    if (!shim_graphics_callback) return NULL; \
    shim_graphics_callback(#name, (void *)retbuf, fmt, ## __VA_ARGS__); \
    debugf("SHIM GRAPHICS: " #name " done.\n"); \
    return retbuf[0] ? retbuf : NULL; \
}
#endif /* __EMSCRIPTEN__ */

/* init/exit are written out by hand instead of via VDECLCB because the
 * window port owns iflags.window_inited: the core checks it before doing
 * end-of-game window output and before calling exit_nhwindows(), so a
 * port that never sets it plays the whole endgame silently and never
 * delivers the exit callback. */
void shim_init_nhwindows(int *argcp, char **argv);
void
shim_init_nhwindows(int *argcp, char **argv)
{
    debugf("SHIM GRAPHICS: shim_init_nhwindows\n");
#ifdef __EMSCRIPTEN__
    if (shim_callback_name) {
        void *args[] = { P2V argcp, P2V argv };

        local_callback(shim_callback_name, "shim_init_nhwindows", NULL,
                       "vpp", args);
    }
#else
    if (shim_graphics_callback)
        shim_graphics_callback("shim_init_nhwindows", NULL, "vpp",
                               P2V argcp, P2V argv);
#endif
    iflags.window_inited = TRUE;
    debugf("SHIM GRAPHICS: shim_init_nhwindows done.\n");
}

void shim_exit_nhwindows(const char *str);
void
shim_exit_nhwindows(const char *str)
{
    debugf("SHIM GRAPHICS: shim_exit_nhwindows\n");
#ifdef __EMSCRIPTEN__
    if (shim_callback_name) {
        void *args[] = { P2V str };

        local_callback(shim_callback_name, "shim_exit_nhwindows", NULL,
                       "vs", args);
    }
#else
    if (shim_graphics_callback)
        shim_graphics_callback("shim_exit_nhwindows", NULL, "vs", P2V str);
#endif
    iflags.window_inited = FALSE;
    debugf("SHIM GRAPHICS: shim_exit_nhwindows done.\n");
}

/* --- menu-driven character selection --------------------------------
 *
 * Ported from 3.6.7's tty_player_selection(), rewritten against the
 * generic windowport API so every prompt reaches the JS client as
 * ordinary yn_function/menu callbacks.  Differences from the tty
 * version:
 *  - no BASE_WINDOW status display (role_selection_prolog) between
 *    menus; the client renders menus as self-contained dialogs
 *  - quitting is impossible: the quit menu entry is omitted and
 *    ESC/cancel answers mean "pick randomly" (this port must never
 *    terminate the process)
 *  - menu titles are ASCII English: jnethack's translated titles live
 *    in wintty.c (not compiled here) and this file must stay ASCII;
 *    all entry texts come from the core's translated data
 */

static void plsel_setup_rolemenu(winid, boolean, int, int, int);
static void plsel_setup_racemenu(winid, boolean, int, int, int);
static void plsel_setup_gendmenu(winid, boolean, int, int, int);
static void plsel_setup_algnmenu(winid, boolean, int, int, int);
static boolean plsel_reset_role_filtering(void);
static void plsel_run_menus(void);

/* add entries a-Archeologist, b-Barbarian, &c to menu being built */
static void
plsel_setup_rolemenu(winid win, boolean filtering, int race, int gend,
                     int algn)
{
    anything any;
    int i;
    boolean role_ok;
    char thisch, lastch = '\0', rolenamebuf[50];

    any = zeroany;
    for (i = 0; roles[i].name.m; i++) {
        role_ok = ok_role(i, race, gend, algn);
        if (filtering && !role_ok)
            continue;
        if (filtering)
            any.a_int = i + 1;
        else
            any.a_string = roles[i].name.m;
        thisch = lowc(*roles[i].filecode);
        if (thisch == lastch)
            thisch = highc(thisch);
        Strcpy(rolenamebuf, roles[i].name.m);
        if (roles[i].name.f) {
            /* role has distinct name for female (C,P) */
            if (gend == 1) {
                /* female already chosen; replace male name */
                Strcpy(rolenamebuf, roles[i].name.f);
            } else if (gend < 0) {
                /* not chosen yet; append slash+female name */
                Strcat(rolenamebuf, "/");
                Strcat(rolenamebuf, roles[i].name.f);
            }
        }
        /* !filtering implies plsel_reset_role_filtering() where we want
           to mark this role as preselected if current filter excludes it */
        add_menu(win, NO_GLYPH, &any, thisch, 0, ATR_NONE, an(rolenamebuf),
                 (!filtering && !role_ok) ? MENU_SELECTED : MENU_UNSELECTED);
        lastch = thisch;
    }
}

static void
plsel_setup_racemenu(winid win, boolean filtering, int role, int gend,
                     int algn)
{
    anything any;
    boolean race_ok;
    int i;
    char this_ch;

    any = zeroany;
    for (i = 0; races[i].noun; i++) {
        race_ok = ok_race(role, i, gend, algn);
        if (filtering && !race_ok)
            continue;
        if (filtering)
            any.a_int = i + 1;
        else
            any.a_string = races[i].noun;
        this_ch = lowc(*races[i].filecode);
        /* filtering: picking race, so choose by first letter, with
           capital letter as unseen accelerator;
           !filtering: resetting filter rather than picking, choose by
           capital letter since lowercase role letters will be present */
        add_menu(win, NO_GLYPH, &any,
                 filtering ? this_ch : highc(this_ch),
                 filtering ? highc(this_ch) : 0,
                 ATR_NONE, races[i].noun,
                 (!filtering && !race_ok) ? MENU_SELECTED : MENU_UNSELECTED);
    }
}

static void
plsel_setup_gendmenu(winid win, boolean filtering, int role, int race,
                     int algn)
{
    anything any;
    boolean gend_ok;
    int i;
    char this_ch;

    any = zeroany;
    for (i = 0; i < ROLE_GENDERS; i++) {
        gend_ok = ok_gend(role, race, i, algn);
        if (filtering && !gend_ok)
            continue;
        if (filtering)
            any.a_int = i + 1;
        else
            any.a_string = genders[i].adj;
        this_ch = lowc(*genders[i].filecode);
        /* (see plsel_setup_racemenu for explanation of selector letters
           and plsel_setup_rolemenu for preselection) */
        add_menu(win, NO_GLYPH, &any,
                 filtering ? this_ch : highc(this_ch),
                 filtering ? highc(this_ch) : 0,
                 ATR_NONE, genders[i].adj,
                 (!filtering && !gend_ok) ? MENU_SELECTED : MENU_UNSELECTED);
    }
}

static void
plsel_setup_algnmenu(winid win, boolean filtering, int role, int race,
                     int gend)
{
    anything any;
    boolean algn_ok;
    int i;
    char this_ch;

    any = zeroany;
    for (i = 0; i < ROLE_ALIGNS; i++) {
        algn_ok = ok_align(role, race, gend, i);
        if (filtering && !algn_ok)
            continue;
        if (filtering)
            any.a_int = i + 1;
        else
            any.a_string = aligns[i].noun; /* jp: noun, not adj */
        this_ch = lowc(*aligns[i].filecode);
        add_menu(win, NO_GLYPH, &any,
                 filtering ? this_ch : highc(this_ch),
                 filtering ? highc(this_ch) : 0,
                 ATR_NONE, aligns[i].noun,
                 (!filtering && !algn_ok) ? MENU_SELECTED : MENU_UNSELECTED);
    }
}

static boolean
plsel_reset_role_filtering(void)
{
    winid win;
    anything any;
    int i, n;
    menu_item *selected = 0;

    win = create_nhwindow(NHW_MENU);
    start_menu(win);
    any = zeroany;

    /* no extra blank line preceding this entry; end_menu supplies one */
    add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE,
             "Unacceptable roles", MENU_UNSELECTED);
    plsel_setup_rolemenu(win, FALSE, ROLE_NONE, ROLE_NONE, ROLE_NONE);

    add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE, "", MENU_UNSELECTED);
    add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE,
             "Unacceptable races", MENU_UNSELECTED);
    plsel_setup_racemenu(win, FALSE, ROLE_NONE, ROLE_NONE, ROLE_NONE);

    add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE, "", MENU_UNSELECTED);
    add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE,
             "Unacceptable genders", MENU_UNSELECTED);
    plsel_setup_gendmenu(win, FALSE, ROLE_NONE, ROLE_NONE, ROLE_NONE);

    add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE, "", MENU_UNSELECTED);
    add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE,
             "Unacceptable alignments", MENU_UNSELECTED);
    plsel_setup_algnmenu(win, FALSE, ROLE_NONE, ROLE_NONE, ROLE_NONE);

    end_menu(win, "Pick all that apply");
    n = select_menu(win, PICK_ANY, &selected);

    if (n > 0) {
        clearrolefilter();
        for (i = 0; i < n; i++)
            (void) setrolefilter(selected[i].item.a_string);

        flags.initrole = flags.initrace = flags.initgend = flags.initalign
            = ROLE_NONE;
    }
    if (selected)
        free((genericptr_t) selected), selected = 0;
    destroy_nhwindow(win);
    return (n > 0) ? TRUE : FALSE;
}

/* try to reduce clutter in the code below... */
#define ROLE flags.initrole
#define RACE flags.initrace
#define GEND flags.initgend
#define ALGN flags.initalign

static void
plsel_run_menus(void)
{
    int i, k, n, choice, nextpick;
    boolean getconfirmation, picksomething;
    char pick4u = 'n';
    char pbuf[QBUFSZ];
    winid win;
    anything any;
    menu_item *selected = 0;

    /* Used to skip "Is this ok?" if player has already specified all
     * four facets of role. */
    picksomething = (ROLE == ROLE_NONE || RACE == ROLE_NONE
                     || GEND == ROLE_NONE || ALGN == ROLE_NONE);
    /* Used for '-@';
     * choose randomly without asking for all unspecified facets.
     */
    if (flags.randomall && picksomething) {
        if (ROLE == ROLE_NONE)
            ROLE = ROLE_RANDOM;
        if (RACE == ROLE_NONE)
            RACE = ROLE_RANDOM;
        if (GEND == ROLE_NONE)
            GEND = ROLE_RANDOM;
        if (ALGN == ROLE_NONE)
            ALGN = ROLE_RANDOM;
    }

    /* prevent unnecessary prompting if role forces race (samurai) or gender
       (valkyrie) or alignment (rogue), or race forces alignment (orc), &c */
    rigid_role_checks();

    /* Should we randomly pick for the player? */
    if (ROLE == ROLE_NONE || RACE == ROLE_NONE || GEND == ROLE_NONE
        || ALGN == ROLE_NONE) {
        /* the prompt string (translated, built by the core) ends in
           "[ynaq]?":
           y - game picks role,&c then asks player to confirm;
           n - player manually chooses via menu selections;
           a - like 'y', but skips confirmation and starts game;
           q - quit... except quitting is not allowed here, so 'q' (and
               any other unexpected answer) is treated like 'y' */
        char *prompt = build_plselection_prompt(pbuf, QBUFSZ,
                                                ROLE, RACE, GEND, ALGN);

        pick4u = lowc(yn_function(prompt, ynaqchars, 'y'));
        if (pick4u != 'n' && pick4u != 'a')
            pick4u = 'y';
    }

 makepicks:
    nextpick = RS_ROLE;
    do {
        if (nextpick == RS_ROLE) {
            nextpick = RS_RACE;
            /* Select a role, if necessary;
               we'll try to be compatible with pre-selected
               race/gender/alignment, but may not succeed. */
            if (ROLE < 0) {
                /* Process the choice */
                if (pick4u == 'y' || pick4u == 'a' || ROLE == ROLE_RANDOM) {
                    /* Pick a random role */
                    k = pick_role(RACE, GEND, ALGN, PICK_RANDOM);
                    if (k < 0) {
                        pline("Incompatible role!");
                        k = randrole(FALSE);
                    }
                } else {
                    /* Prompt for a role */
                    win = create_nhwindow(NHW_MENU);
                    start_menu(win);
                    /* populate the menu with role choices */
                    plsel_setup_rolemenu(win, TRUE, RACE, GEND, ALGN);
                    /* add miscellaneous menu entries */
                    role_menu_extra(ROLE_RANDOM, win, TRUE);
                    any = zeroany; /* separator, not a choice */
                    add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE, "",
                             MENU_UNSELECTED);
                    role_menu_extra(RS_RACE, win, FALSE);
                    role_menu_extra(RS_GENDER, win, FALSE);
                    role_menu_extra(RS_ALGNMNT, win, FALSE);
                    if (gotrolefilter())
                        role_menu_extra(RS_filter, win, FALSE);
                    /* (no quit entry; ESC picks randomly instead) */
                    end_menu(win, "Pick a role or profession");
                    n = select_menu(win, PICK_ONE, &selected);
                    /*
                     * PICK_ONE with preselected choice behaves strangely:
                     *  n == -1 -- <escape>, so pick randomly (tty quits);
                     *  n ==  0 -- explicitly chose preselected entry,
                     *             toggling it off, so use it;
                     *  n ==  1 -- implicitly chose preselected entry
                     *             with <space> or <return>;
                     *  n ==  2 -- explicitly chose a different entry, so
                     *             both it and preselected one are in list.
                     */
                    if (n > 0) {
                        choice = selected[0].item.a_int;
                        if (n > 1 && choice == ROLE_RANDOM)
                            choice = selected[1].item.a_int;
                    } else
                        choice = ROLE_RANDOM; /* ESC: random, never quit */
                    if (selected)
                        free((genericptr_t) selected), selected = 0;
                    destroy_nhwindow(win);

                    if (choice == RS_menu_arg(RS_ALGNMNT)) {
                        ALGN = k = ROLE_NONE;
                        nextpick = RS_ALGNMNT;
                    } else if (choice == RS_menu_arg(RS_GENDER)) {
                        GEND = k = ROLE_NONE;
                        nextpick = RS_GENDER;
                    } else if (choice == RS_menu_arg(RS_RACE)) {
                        RACE = k = ROLE_NONE;
                        nextpick = RS_RACE;
                    } else if (choice == RS_menu_arg(RS_filter)) {
                        ROLE = k = ROLE_NONE;
                        (void) plsel_reset_role_filtering();
                        nextpick = RS_ROLE;
                    } else if (choice == ROLE_RANDOM) {
                        k = pick_role(RACE, GEND, ALGN, PICK_RANDOM);
                        if (k < 0)
                            k = randrole(FALSE);
                    } else {
                        k = choice - 1;
                    }
                }
                ROLE = k;
            } /* needed role */
        }     /* picking role */

        if (nextpick == RS_RACE) {
            nextpick = (ROLE < 0) ? RS_ROLE : RS_GENDER;
            /* Select a race, if necessary;
               force compatibility with role, try for compatibility
               with pre-selected gender/alignment. */
            if (RACE < 0 || !validrace(ROLE, RACE)) {
                /* no race yet, or pre-selected race not valid */
                if (pick4u == 'y' || pick4u == 'a' || RACE == ROLE_RANDOM) {
                    k = pick_race(ROLE, GEND, ALGN, PICK_RANDOM);
                    if (k < 0) {
                        pline("Incompatible race!");
                        k = randrace(ROLE);
                    }
                } else { /* pick4u == 'n' */
                    /* Count the number of valid races */
                    n = 0; /* number valid */
                    k = 0; /* valid race */
                    for (i = 0; races[i].noun; i++)
                        if (ok_race(ROLE, i, GEND, ALGN)) {
                            n++;
                            k = i;
                        }
                    if (n == 0) {
                        for (i = 0; races[i].noun; i++)
                            if (validrace(ROLE, i)) {
                                n++;
                                k = i;
                            }
                    }
                    /* Permit the user to pick, if there is more than one */
                    if (n > 1) {
                        win = create_nhwindow(NHW_MENU);
                        start_menu(win);
                        any = zeroany; /* zero out all bits */
                        plsel_setup_racemenu(win, TRUE, ROLE, GEND, ALGN);
                        role_menu_extra(ROLE_RANDOM, win, TRUE);
                        any.a_int = 0; /* separator, not a choice */
                        add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE, "",
                                 MENU_UNSELECTED);
                        role_menu_extra(RS_ROLE, win, FALSE);
                        role_menu_extra(RS_GENDER, win, FALSE);
                        role_menu_extra(RS_ALGNMNT, win, FALSE);
                        if (gotrolefilter())
                            role_menu_extra(RS_filter, win, FALSE);
                        end_menu(win, "Pick a race or species");
                        n = select_menu(win, PICK_ONE, &selected);
                        if (n > 0) {
                            choice = selected[0].item.a_int;
                            if (n > 1 && choice == ROLE_RANDOM)
                                choice = selected[1].item.a_int;
                        } else
                            choice = ROLE_RANDOM;
                        if (selected)
                            free((genericptr_t) selected), selected = 0;
                        destroy_nhwindow(win);

                        if (choice == RS_menu_arg(RS_ALGNMNT)) {
                            ALGN = k = ROLE_NONE;
                            nextpick = RS_ALGNMNT;
                        } else if (choice == RS_menu_arg(RS_GENDER)) {
                            GEND = k = ROLE_NONE;
                            nextpick = RS_GENDER;
                        } else if (choice == RS_menu_arg(RS_ROLE)) {
                            ROLE = k = ROLE_NONE;
                            nextpick = RS_ROLE;
                        } else if (choice == RS_menu_arg(RS_filter)) {
                            RACE = k = ROLE_NONE;
                            if (plsel_reset_role_filtering())
                                nextpick = RS_ROLE;
                            else
                                nextpick = RS_RACE;
                        } else if (choice == ROLE_RANDOM) {
                            k = pick_race(ROLE, GEND, ALGN, PICK_RANDOM);
                            if (k < 0)
                                k = randrace(ROLE);
                        } else {
                            k = choice - 1;
                        }
                    }
                }
                RACE = k;
            } /* needed race */
        }     /* picking race */

        if (nextpick == RS_GENDER) {
            nextpick = (ROLE < 0) ? RS_ROLE : (RACE < 0) ? RS_RACE
                       : RS_ALGNMNT;
            /* Select a gender, if necessary;
               force compatibility with role/race, try for compatibility
               with pre-selected alignment. */
            if (GEND < 0 || !validgend(ROLE, RACE, GEND)) {
                /* no gender yet, or pre-selected gender not valid */
                if (pick4u == 'y' || pick4u == 'a' || GEND == ROLE_RANDOM) {
                    k = pick_gend(ROLE, RACE, ALGN, PICK_RANDOM);
                    if (k < 0) {
                        pline("Incompatible gender!");
                        k = randgend(ROLE, RACE);
                    }
                } else { /* pick4u == 'n' */
                    /* Count the number of valid genders */
                    n = 0; /* number valid */
                    k = 0; /* valid gender */
                    for (i = 0; i < ROLE_GENDERS; i++)
                        if (ok_gend(ROLE, RACE, i, ALGN)) {
                            n++;
                            k = i;
                        }
                    if (n == 0) {
                        for (i = 0; i < ROLE_GENDERS; i++)
                            if (validgend(ROLE, RACE, i)) {
                                n++;
                                k = i;
                            }
                    }
                    /* Permit the user to pick, if there is more than one */
                    if (n > 1) {
                        win = create_nhwindow(NHW_MENU);
                        start_menu(win);
                        any = zeroany; /* zero out all bits */
                        plsel_setup_gendmenu(win, TRUE, ROLE, RACE, ALGN);
                        role_menu_extra(ROLE_RANDOM, win, TRUE);
                        any.a_int = 0; /* separator, not a choice */
                        add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE, "",
                                 MENU_UNSELECTED);
                        role_menu_extra(RS_ROLE, win, FALSE);
                        role_menu_extra(RS_RACE, win, FALSE);
                        role_menu_extra(RS_ALGNMNT, win, FALSE);
                        if (gotrolefilter())
                            role_menu_extra(RS_filter, win, FALSE);
                        end_menu(win, "Pick a gender or sex");
                        n = select_menu(win, PICK_ONE, &selected);
                        if (n > 0) {
                            choice = selected[0].item.a_int;
                            if (n > 1 && choice == ROLE_RANDOM)
                                choice = selected[1].item.a_int;
                        } else
                            choice = ROLE_RANDOM;
                        if (selected)
                            free((genericptr_t) selected), selected = 0;
                        destroy_nhwindow(win);

                        if (choice == RS_menu_arg(RS_ALGNMNT)) {
                            ALGN = k = ROLE_NONE;
                            nextpick = RS_ALGNMNT;
                        } else if (choice == RS_menu_arg(RS_RACE)) {
                            RACE = k = ROLE_NONE;
                            nextpick = RS_RACE;
                        } else if (choice == RS_menu_arg(RS_ROLE)) {
                            ROLE = k = ROLE_NONE;
                            nextpick = RS_ROLE;
                        } else if (choice == RS_menu_arg(RS_filter)) {
                            GEND = k = ROLE_NONE;
                            if (plsel_reset_role_filtering())
                                nextpick = RS_ROLE;
                            else
                                nextpick = RS_GENDER;
                        } else if (choice == ROLE_RANDOM) {
                            k = pick_gend(ROLE, RACE, ALGN, PICK_RANDOM);
                            if (k < 0)
                                k = randgend(ROLE, RACE);
                        } else {
                            k = choice - 1;
                        }
                    }
                }
                GEND = k;
            } /* needed gender */
        }     /* picking gender */

        if (nextpick == RS_ALGNMNT) {
            nextpick = (ROLE < 0) ? RS_ROLE : (RACE < 0) ? RS_RACE
                       : RS_GENDER;
            /* Select an alignment, if necessary;
               force compatibility with role/race/gender. */
            if (ALGN < 0 || !validalign(ROLE, RACE, ALGN)) {
                /* no alignment yet, or pre-selected alignment not valid */
                if (pick4u == 'y' || pick4u == 'a' || ALGN == ROLE_RANDOM) {
                    k = pick_align(ROLE, RACE, GEND, PICK_RANDOM);
                    if (k < 0) {
                        pline("Incompatible alignment!");
                        k = randalign(ROLE, RACE);
                    }
                } else { /* pick4u == 'n' */
                    /* Count the number of valid alignments */
                    n = 0; /* number valid */
                    k = 0; /* valid alignment */
                    for (i = 0; i < ROLE_ALIGNS; i++)
                        if (ok_align(ROLE, RACE, GEND, i)) {
                            n++;
                            k = i;
                        }
                    if (n == 0) {
                        for (i = 0; i < ROLE_ALIGNS; i++)
                            if (validalign(ROLE, RACE, i)) {
                                n++;
                                k = i;
                            }
                    }
                    /* Permit the user to pick, if there is more than one */
                    if (n > 1) {
                        win = create_nhwindow(NHW_MENU);
                        start_menu(win);
                        any = zeroany; /* zero out all bits */
                        plsel_setup_algnmenu(win, TRUE, ROLE, RACE, GEND);
                        role_menu_extra(ROLE_RANDOM, win, TRUE);
                        any.a_int = 0; /* separator, not a choice */
                        add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE, "",
                                 MENU_UNSELECTED);
                        role_menu_extra(RS_ROLE, win, FALSE);
                        role_menu_extra(RS_RACE, win, FALSE);
                        role_menu_extra(RS_GENDER, win, FALSE);
                        if (gotrolefilter())
                            role_menu_extra(RS_filter, win, FALSE);
                        end_menu(win, "Pick an alignment or creed");
                        n = select_menu(win, PICK_ONE, &selected);
                        if (n > 0) {
                            choice = selected[0].item.a_int;
                            if (n > 1 && choice == ROLE_RANDOM)
                                choice = selected[1].item.a_int;
                        } else
                            choice = ROLE_RANDOM;
                        if (selected)
                            free((genericptr_t) selected), selected = 0;
                        destroy_nhwindow(win);

                        if (choice == RS_menu_arg(RS_GENDER)) {
                            GEND = k = ROLE_NONE;
                            nextpick = RS_GENDER;
                        } else if (choice == RS_menu_arg(RS_RACE)) {
                            RACE = k = ROLE_NONE;
                            nextpick = RS_RACE;
                        } else if (choice == RS_menu_arg(RS_ROLE)) {
                            ROLE = k = ROLE_NONE;
                            nextpick = RS_ROLE;
                        } else if (choice == RS_menu_arg(RS_filter)) {
                            ALGN = k = ROLE_NONE;
                            if (plsel_reset_role_filtering())
                                nextpick = RS_ROLE;
                            else
                                nextpick = RS_ALGNMNT;
                        } else if (choice == ROLE_RANDOM) {
                            k = pick_align(ROLE, RACE, GEND, PICK_RANDOM);
                            if (k < 0)
                                k = randalign(ROLE, RACE);
                        } else {
                            k = choice - 1;
                        }
                    }
                }
                ALGN = k;
            } /* needed alignment */
        }     /* picking alignment */

    } while (ROLE < 0 || RACE < 0 || GEND < 0 || ALGN < 0);

    /*
     *  Role, race, &c have now been determined;
     *  ask for confirmation and maybe go back to choose all over again.
     *
     *  No 'a' (rename) entry -- plname is handled by shim_askname --
     *  and no 'q' (quit) entry; ESC counts as "yes".
     */
    getconfirmation = (picksomething && pick4u != 'a' && !flags.randomall);
    while (getconfirmation) {
        win = create_nhwindow(NHW_MENU);
        start_menu(win);
        any = zeroany; /* zero out all bits */
        /* summary line "<alignment> <gender> <race> <role>" built by the
           core from its translated data */
        (void) root_plselection_prompt(pbuf, QBUFSZ,
                                       ROLE, RACE, GEND, ALGN);
        add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE, pbuf,
                 MENU_UNSELECTED);
        /* blank separator */
        add_menu(win, NO_GLYPH, &any, 0, 0, ATR_NONE, "", MENU_UNSELECTED);
        any.a_int = 1;
        add_menu(win, NO_GLYPH, &any, 'y', 0, ATR_NONE, "Yes; start game",
                 MENU_SELECTED);
        any.a_int = 2;
        add_menu(win, NO_GLYPH, &any, 'n', 0, ATR_NONE,
                 "No; choose role again", MENU_UNSELECTED);
        end_menu(win, "Is this ok? [yn]");
        n = select_menu(win, PICK_ONE, &selected);
        /* ESC or Space/Return both count as "yes" -- never quit */
        choice = (n > 0) ? selected[n - 1].item.a_int : 1;
        if (selected)
            free((genericptr_t) selected), selected = 0;
        destroy_nhwindow(win);

        if (choice == 2) {
            /* start fresh, but bypass "shall I pick everything for you?"
               step; any partial role selection via config file, command
               line, or name suffix is discarded this time */
            pick4u = 'n';
            ROLE = RACE = GEND = ALGN = ROLE_NONE;
            goto makepicks;
        }
        getconfirmation = FALSE;
    }
}

#undef ROLE
#undef RACE
#undef GEND
#undef ALGN

/* 3.6.7 has no genl_player_setup, so the port must resolve the
 * character itself.  The callback gives the client a chance to set
 * flags.initrole &c through nethackGlobal.globals; a facet left at
 * ROLE_NONE afterwards is chosen interactively with menus (see
 * plsel_run_menus above), while ROLE_RANDOM facets are resolved
 * randomly without prompting.  A client that wants no dialogs at all
 * sets all four facets to ROLE_RANDOM in its shim_player_selection
 * handler. */
void shim_player_selection(void);
void
shim_player_selection(void)
{
    debugf("SHIM GRAPHICS: shim_player_selection\n");
#ifdef __EMSCRIPTEN__
    if (shim_callback_name) {
        void *args[] = { NULL };

        local_callback(shim_callback_name, "shim_player_selection", NULL,
                       "v", args);
    }
#else
    if (shim_graphics_callback)
        shim_graphics_callback("shim_player_selection", NULL, "v");
#endif
    if (flags.initrole == ROLE_NONE || flags.initrace == ROLE_NONE
        || flags.initgend == ROLE_NONE || flags.initalign == ROLE_NONE)
        plsel_run_menus();

    if (flags.initrole < 0)
        flags.initrole = ROLE_RANDOM;
    if (flags.initrace < 0)
        flags.initrace = ROLE_RANDOM;
    if (flags.initgend < 0)
        flags.initgend = ROLE_RANDOM;
    if (flags.initalign < 0)
        flags.initalign = ROLE_RANDOM;
    rigid_role_checks();
    debugf("SHIM GRAPHICS: shim_player_selection done.\n");
}

/* The client fills plname[] through nethackGlobal.globals.plname (the
 * "s" setter writes UTF-8, so convert to the internal code afterwards;
 * clients must keep the name short -- plname[] is PL_NSIZ bytes). */
void shim_askname(void);
void
shim_askname(void)
{
    debugf("SHIM GRAPHICS: shim_askname\n");
#ifdef __EMSCRIPTEN__
    if (shim_callback_name) {
        void *args[] = { NULL };

        local_callback(shim_callback_name, "shim_askname", NULL, "v", args);
    }
#else
    if (shim_graphics_callback)
        shim_graphics_callback("shim_askname", NULL, "v");
#endif
    if (!plname[0]) {
        Strcpy(plname, "wasm");
    } else {
        const char *ic = str2ic(plname);

        (void) strncpy(plname, ic, PL_NSIZ - 1);
        plname[PL_NSIZ - 1] = '\0';
    }
    debugf("SHIM GRAPHICS: shim_askname done.\n");
}

VDECLCB(shim_get_nh_event, (void), "v")
VDECLCB(shim_suspend_nhwindows, (const char *str), "vs", P2V str)
VDECLCB(shim_resume_nhwindows, (void), "v")
DECLCB(winid, shim_create_nhwindow, (int type), "ii", A2P type)
VDECLCB(shim_clear_nhwindow, (winid window), "vi", A2P window)
VDECLCB(shim_display_nhwindow, (winid window, BOOLEAN_P blocking), "vib",
    A2P window, A2P blocking)
VDECLCB(shim_destroy_nhwindow, (winid window), "vi", A2P window)
VDECLCB(shim_curs, (winid a, int x, int y), "viii", A2P a, A2P x, A2P y)
VDECLCB(shim_putstr, (winid w, int attr, const char *str), "viis",
    A2P w, A2P attr, P2V str)
VDECLCB(shim_display_file, (const char *name, BOOLEAN_P complain), "vsb",
    P2V name, A2P complain)
VDECLCB(shim_start_menu, (winid window), "vi", A2P window)
VDECLCB(shim_add_menu,
    (winid window, int glyph, const ANY_P *identifier, CHAR_P ch,
     CHAR_P gch, int attr, const char *str, BOOLEAN_P preselected),
    "viip00isb",
    A2P window, A2P glyph, P2V identifier, A2P ch, A2P gch, A2P attr,
    P2V str, A2P preselected)
VDECLCB(shim_end_menu, (winid window, const char *prompt), "vis",
    A2P window, P2V prompt)
/* XXX: shim_select_menu menu_list is an output */
DECLCB(int, shim_select_menu, (winid window, int how, MENU_ITEM_P **menu_list),
    "iiip", A2P window, A2P how, P2V menu_list)
DECLCB(char, shim_message_menu, (CHAR_P let, int how, const char *mesg),
    "ciis", A2P let, A2P how, P2V mesg)
/* Mirror NetHack 5.0's shim: drive the permanent inventory window from
 * C instead of bouncing through the JS callback (which would re-enter
 * Asyncify).  display_inventory() repopulates WIN_INVEN through the
 * normal start_menu/add_menu/select_menu window calls; the client
 * treats WIN_INVEN menus as a non-blocking background window. */
void shim_update_inventory(void);
void
shim_update_inventory(void)
{
    if (iflags.perm_invent && iflags.window_inited && WIN_INVEN != WIN_ERR)
        display_inventory((char *) 0, FALSE);
}

VDECLCB(shim_mark_synch, (void), "v")
VDECLCB(shim_wait_synch, (void), "v")
#ifdef CLIPPING
VDECLCB(shim_cliparound, (int x, int y), "vii", A2P x, A2P y)
#endif
#ifdef POSITIONBAR
VDECLCB(shim_update_positionbar, (char *posbar), "vs", P2V posbar)
#endif

/* 3.6.7 print_glyph only gets glyph numbers; derive the displayable
 * char/color/special flags with mapglyph() here so the JS side does not
 * have to duplicate the symbol tables. */
void shim_print_glyph(winid w, XCHAR_P x, XCHAR_P y, int glyph, int bkglyph);
void
shim_print_glyph(winid w, XCHAR_P x, XCHAR_P y, int glyph, int bkglyph)
{
    int ch = 0, color = NO_COLOR;
    unsigned special = 0;

    debugf("SHIM GRAPHICS: shim_print_glyph\n");
    (void) mapglyph(glyph, &ch, &color, &special, x, y, 0);
#ifdef __EMSCRIPTEN__
    if (shim_callback_name) {
        void *args[] = { A2P w,     A2P x,     A2P y,       A2P glyph,
                         A2P bkglyph, A2P ch,  A2P color,   A2P special };

        local_callback(shim_callback_name, "shim_print_glyph", NULL,
                       "viiiiiiii", args);
    }
#else
    if (shim_graphics_callback)
        shim_graphics_callback("shim_print_glyph", NULL, "viiiiiiii",
                               A2P w, A2P x, A2P y, A2P glyph, A2P bkglyph,
                               A2P ch, A2P color, A2P special);
#endif
    debugf("SHIM GRAPHICS: shim_print_glyph done.\n");
}

VDECLCB(shim_raw_print, (const char *str), "vs", P2V str)
VDECLCB(shim_raw_print_bold, (const char *str), "vs", P2V str)
DECLCB(int, shim_nhgetch, (void), "i")
DECLCB(int, shim_nh_poskey, (int *x, int *y, int *mod), "ippp",
    P2V x, P2V y, P2V mod)
VDECLCB(shim_nhbell, (void), "v")
DECLCB(int, shim_doprev_message, (void), "i")
DECLCB(char, shim_yn_function,
    (const char *query, const char *resp, CHAR_P def), "css0",
    P2V query, P2V resp, A2P def)

/* getlin: JS writes the answer (UTF-8, "\033" to cancel) into bufp;
 * convert it to the internal code before handing it to the core.  The
 * writer must stay within BUFSZ bytes. */
void shim_getlin(const char *query, char *bufp);
void
shim_getlin(const char *query, char *bufp)
{
    debugf("SHIM GRAPHICS: shim_getlin\n");
    bufp[0] = '\0';
#ifdef __EMSCRIPTEN__
    if (!shim_callback_name) {
        Strcpy(bufp, "\033");
        return;
    }
    {
        void *args[] = { P2V query, P2V bufp };

        local_callback(shim_callback_name, "shim_getlin", NULL, "vsp", args);
    }
#else
    if (!shim_graphics_callback) {
        Strcpy(bufp, "\033");
        return;
    }
    shim_graphics_callback("shim_getlin", NULL, "vsp", P2V query, P2V bufp);
#endif
    if (bufp[0] && bufp[0] != '\033') {
        const char *ic = str2ic(bufp);

        (void) strncpy(bufp, ic, BUFSZ - 1);
        bufp[BUFSZ - 1] = '\0';
    }
    debugf("SHIM GRAPHICS: shim_getlin done.\n");
}

DECLCB(int, shim_get_ext_cmd, (void), "i")
VDECLCB(shim_number_pad, (int state), "vi", A2P state)
VDECLCB(shim_delay_output, (void), "v")
VDECLCB(shim_change_color, (int color, long rgb, int reverse), "viii",
    A2P color, A2P rgb, A2P reverse)
VDECLCB(shim_change_background, (int white_or_black), "vi",
    A2P white_or_black)
DECLCB(short, set_shim_font_name, (winid window_type, char *font_name),
    "2is", A2P window_type, P2V font_name)
SDECLCB(shim_get_color_string, (void), "sv")
VDECLCB(shim_preference_update, (const char *pref), "vs", P2V pref)

/* getmsghistory: JS returns UTF-8 (saved message history is written
 * back into the save file), so convert to the internal code. */
char *shim_getmsghistory(BOOLEAN_P init);
char *
shim_getmsghistory(BOOLEAN_P init)
{
    static char retbuf[SHIM_STRBUF_SZ];

    retbuf[0] = '\0';
    debugf("SHIM GRAPHICS: shim_getmsghistory\n");
#ifdef __EMSCRIPTEN__
    if (!shim_callback_name)
        return NULL;
    {
        void *args[] = { A2P init };

        local_callback(shim_callback_name, "shim_getmsghistory",
                       (void *) retbuf, "sb", args);
    }
#else
    if (!shim_graphics_callback)
        return NULL;
    shim_graphics_callback("shim_getmsghistory", (void *) retbuf, "sb",
                           A2P init);
#endif
    if (retbuf[0]) {
        const char *ic = str2ic(retbuf);

        (void) strncpy(retbuf, ic, sizeof retbuf - 1);
        retbuf[sizeof retbuf - 1] = '\0';
    }
    debugf("SHIM GRAPHICS: shim_getmsghistory done.\n");
    return retbuf[0] ? retbuf : NULL;
}

VDECLCB(shim_putmsghistory, (const char *msg, BOOLEAN_P restoring_msghist),
    "vsb", P2V msg, A2P restoring_msghist)
VDECLCB(shim_status_init, (void), "v")
#ifdef STATUS_HILITES
/* XXX: the second argument to shim_status_update is sometimes a string
 * and sometimes a pointer to something else (condition masks) */
VDECLCB(shim_status_update,
    (int fldidx, genericptr_t ptr, int chg, int percent, int color,
     unsigned long *colormasks),
    "vipiiip",
    A2P fldidx, P2V ptr, A2P chg, A2P percent, A2P color, P2V colormasks)
#endif

/* tty-specific entry points with no shim equivalent */
void shim_start_screen(void);
void
shim_start_screen(void)
{
}

void shim_end_screen(void);
void
shim_end_screen(void)
{
}

#ifdef __EMSCRIPTEN__
/* Synchronous cell description for the client (farlook / getpos
 * autodescribe text).  Called from JS via ccall while the core sits
 * suspended in an input callback; do_screen_description() only builds
 * strings from remembered glyphs, so it never re-enters the window
 * procs (no Asyncify re-suspend).
 * Returns "firstmatch\nfull_description" in the internal code (EUC),
 * or "" when the cell is out of range or nothing is known about it.
 * JS callers must decode the returned pointer themselves. */
const char *shim_describe_cell(int x, int y);

EMSCRIPTEN_KEEPALIVE
const char *
shim_describe_cell(int x, int y)
{
    static char retbuf[SHIM_STRBUF_SZ];
    char out_str[BUFSZ];
    const char *firstmatch = 0;
    coord cc;

    retbuf[0] = '\0';
    if (x < 1 || x >= COLNO || y < 0 || y >= ROWNO)
        return retbuf;
    cc.x = (xchar) x;
    cc.y = (xchar) y;
    if (do_screen_description(cc, TRUE, 0, out_str, &firstmatch,
                              (struct permonst **) 0) > 0
        && firstmatch && *firstmatch)
        (void) snprintf(retbuf, sizeof retbuf, "%s\n%s", firstmatch,
                        out_str);
    return retbuf;
}
#endif /* __EMSCRIPTEN__ */

/* Interface definition used in windows.c */
struct window_procs shim_procs = {
    "shim",
    (0
     | WC_ASCII_MAP
     | WC_MOUSE_SUPPORT
     | WC_COLOR | WC_HILITE_PET | WC_INVERSE | WC_EIGHT_BIT_IN),
    (0
#if defined(STATUS_HILITES)
     | WC2_HILITE_STATUS | WC2_FLUSH_STATUS | WC2_RESET_STATUS
#endif
     | WC2_DARKGRAY | WC2_SUPPRESS_HIST),
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 }, /* color availability */
    shim_init_nhwindows, shim_player_selection, shim_askname,
    shim_get_nh_event, shim_exit_nhwindows, shim_suspend_nhwindows,
    shim_resume_nhwindows, shim_create_nhwindow, shim_clear_nhwindow,
    shim_display_nhwindow, shim_destroy_nhwindow, shim_curs, shim_putstr,
    genl_putmixed, shim_display_file, shim_start_menu, shim_add_menu,
    shim_end_menu, shim_select_menu, shim_message_menu,
    shim_update_inventory, shim_mark_synch, shim_wait_synch,
#ifdef CLIPPING
    shim_cliparound,
#endif
#ifdef POSITIONBAR
    shim_update_positionbar,
#endif
    shim_print_glyph, shim_raw_print, shim_raw_print_bold, shim_nhgetch,
    shim_nh_poskey, shim_nhbell, shim_doprev_message, shim_yn_function,
    shim_getlin, shim_get_ext_cmd, shim_number_pad, shim_delay_output,
#ifdef CHANGE_COLOR
    shim_change_color,
#ifdef MAC
    shim_change_background, set_shim_font_name,
#endif
    shim_get_color_string,
#endif
    shim_start_screen, shim_end_screen,
    genl_outrip, /* rip.c is compiled with -DTEXT_TOMBSTONE; the
                    tombstone arrives as putstr calls on a text window */
    shim_preference_update,
    shim_getmsghistory, shim_putmsghistory,
    shim_status_init,
    genl_status_finish, genl_status_enablefield,
#ifdef STATUS_HILITES
    shim_status_update,
#else
    genl_status_update,
#endif
    genl_can_suspend_no,
};


#endif /* SHIM_GRAPHICS */
