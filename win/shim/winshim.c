/* winshim.c -- stub windowing port for JNetHack 3.6.7 WASM builds.
 *
 * Phase 1 placeholder: satisfies the window_procs interface so the game
 * links under emscripten without any terminal library.  Message output
 * goes to stdout so a headless boot can be observed; every input entry
 * point cancels (ESC / 'q' / no selection).  The JS callback mechanism
 * (as in NetHack 5.0 win/shim) is planned for Phase 2.
 *
 * Build with -DSHIM_GRAPHICS -DNOTTYGRAPHICS (see sys/wasm/Makefile.wasm).
 */

#include "hack.h"

#ifdef SHIM_GRAPHICS

static void shim_init_nhwindows(int *, char **);
static void shim_player_selection(void);
static void shim_askname(void);
static void shim_get_nh_event(void);
static void shim_exit_nhwindows(const char *);
static void shim_suspend_nhwindows(const char *);
static void shim_resume_nhwindows(void);
static winid shim_create_nhwindow(int);
static void shim_clear_nhwindow(winid);
static void shim_display_nhwindow(winid, BOOLEAN_P);
static void shim_destroy_nhwindow(winid);
static void shim_curs(winid, int, int);
static void shim_putstr(winid, int, const char *);
static void shim_display_file(const char *, BOOLEAN_P);
static void shim_start_menu(winid);
static void shim_add_menu(winid, int, const ANY_P *, CHAR_P, CHAR_P, int,
                          const char *, BOOLEAN_P);
static void shim_end_menu(winid, const char *);
static int shim_select_menu(winid, int, MENU_ITEM_P **);
static void shim_update_inventory(void);
static void shim_mark_synch(void);
static void shim_wait_synch(void);
#ifdef CLIPPING
static void shim_cliparound(int, int);
#endif
static void shim_print_glyph(winid, XCHAR_P, XCHAR_P, int, int);
static void shim_raw_print(const char *);
static void shim_raw_print_bold(const char *);
static int shim_nhgetch(void);
static int shim_nh_poskey(int *, int *, int *);
static void shim_nhbell(void);
static int shim_doprev_message(void);
static char shim_yn_function(const char *, const char *, CHAR_P);
static void shim_getlin(const char *, char *);
static int shim_get_ext_cmd(void);
static void shim_number_pad(int);
static void shim_delay_output(void);
static void shim_start_screen(void);
static void shim_end_screen(void);
static void shim_outrip(winid, int, time_t);

static void
shim_init_nhwindows(int *argcp, char **argv)
{
    nhUse(argcp);
    nhUse(argv);
    iflags.window_inited = TRUE;
}

static void
shim_player_selection(void)
{
    /* nothing to ask; unresolved role/race/gender/alignment are randomized
       by the core when initrole etc. stay ROLE_RANDOM */
    if (flags.initrole < 0)
        flags.initrole = ROLE_RANDOM;
    if (flags.initrace < 0)
        flags.initrace = ROLE_RANDOM;
    if (flags.initgend < 0)
        flags.initgend = ROLE_RANDOM;
    if (flags.initalign < 0)
        flags.initalign = ROLE_RANDOM;
    rigid_role_checks();
}

static void
shim_askname(void)
{
    Strcpy(plname, "wasm");
}

static void
shim_get_nh_event(void)
{
}

static void
shim_exit_nhwindows(const char *str)
{
    if (str)
        printf("%s\n", str);
}

static void
shim_suspend_nhwindows(const char *str)
{
    nhUse(str);
}

static void
shim_resume_nhwindows(void)
{
}

static winid
shim_create_nhwindow(int type)
{
    static winid nextid = 0;

    nhUse(type);
    return ++nextid;
}

static void
shim_clear_nhwindow(winid window)
{
    nhUse(window);
}

static void
shim_display_nhwindow(winid window, BOOLEAN_P blocking)
{
    nhUse(window);
    nhUse(blocking);
}

static void
shim_destroy_nhwindow(winid window)
{
    nhUse(window);
}

static void
shim_curs(winid window, int x, int y)
{
    nhUse(window);
    nhUse(x);
    nhUse(y);
}

static void
shim_putstr(winid window, int attr, const char *str)
{
    nhUse(attr);
    printf("[win %d] %s\n", window, str ? str : "");
}

static void
shim_display_file(const char *fname, BOOLEAN_P complain)
{
    nhUse(fname);
    nhUse(complain);
}

static void
shim_start_menu(winid window)
{
    nhUse(window);
}

static void
shim_add_menu(winid window, int glyph, const ANY_P *identifier,
              CHAR_P ch, CHAR_P gch, int attr, const char *str,
              BOOLEAN_P preselected)
{
    nhUse(window);
    nhUse(glyph);
    nhUse(identifier);
    nhUse(ch);
    nhUse(gch);
    nhUse(attr);
    nhUse(preselected);
    printf("[menu] %s\n", str ? str : "");
}

static void
shim_end_menu(winid window, const char *prompt)
{
    nhUse(window);
    if (prompt)
        printf("[menu prompt] %s\n", prompt);
}

static int
shim_select_menu(winid window, int how, MENU_ITEM_P **menu_list)
{
    nhUse(window);
    nhUse(how);
    *menu_list = (MENU_ITEM_P *) 0;
    return 0; /* nothing selected / cancelled */
}

static void
shim_update_inventory(void)
{
}

static void
shim_mark_synch(void)
{
}

static void
shim_wait_synch(void)
{
}

#ifdef CLIPPING
static void
shim_cliparound(int x, int y)
{
    nhUse(x);
    nhUse(y);
}
#endif

static void
shim_print_glyph(winid window, XCHAR_P x, XCHAR_P y, int glyph, int bkglyph)
{
    nhUse(window);
    nhUse(x);
    nhUse(y);
    nhUse(glyph);
    nhUse(bkglyph);
}

static void
shim_raw_print(const char *str)
{
    printf("%s\n", str ? str : "");
}

static void
shim_raw_print_bold(const char *str)
{
    shim_raw_print(str);
}

static int
shim_nhgetch(void)
{
    return '\033'; /* always cancel */
}

static int
shim_nh_poskey(int *x, int *y, int *mod)
{
    nhUse(x);
    nhUse(y);
    nhUse(mod);
    return '\033';
}

static void
shim_nhbell(void)
{
}

static int
shim_doprev_message(void)
{
    return 0;
}

static char
shim_yn_function(const char *query, const char *resp, CHAR_P def)
{
    printf("[yn] %s\n", query ? query : "");
    nhUse(resp);
    return def ? def : 'q';
}

static void
shim_getlin(const char *query, char *bufp)
{
    printf("[getlin] %s\n", query ? query : "");
    Strcpy(bufp, "\033");
}

static int
shim_get_ext_cmd(void)
{
    return -1;
}

static void
shim_number_pad(int state)
{
    nhUse(state);
}

static void
shim_delay_output(void)
{
}

static void
shim_start_screen(void)
{
}

static void
shim_end_screen(void)
{
}

/* genl_outrip lives in rip.c but is only compiled in when a graphical
   or tty port is; provide our own no-op instead */
static void
shim_outrip(winid tmpwin, int how, time_t when)
{
    nhUse(tmpwin);
    nhUse(how);
    nhUse(when);
}

struct window_procs shim_procs = {
    "shim",
    (WC_COLOR | WC_HILITE_PET | WC_INVERSE | WC_EIGHT_BIT_IN),
    (0
#if defined(STATUS_HILITES)
     | WC2_HILITE_STATUS | WC2_FLUSH_STATUS | WC2_RESET_STATUS
#endif
     | WC2_DARKGRAY),
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
    shim_init_nhwindows, shim_player_selection, shim_askname,
    shim_get_nh_event, shim_exit_nhwindows, shim_suspend_nhwindows,
    shim_resume_nhwindows, shim_create_nhwindow, shim_clear_nhwindow,
    shim_display_nhwindow, shim_destroy_nhwindow, shim_curs, shim_putstr,
    genl_putmixed, shim_display_file, shim_start_menu, shim_add_menu,
    shim_end_menu, shim_select_menu, genl_message_menu,
    shim_update_inventory, shim_mark_synch, shim_wait_synch,
#ifdef CLIPPING
    shim_cliparound,
#endif
#ifdef POSITIONBAR
    (void (*)(char *)) 0,
#endif
    shim_print_glyph, shim_raw_print, shim_raw_print_bold, shim_nhgetch,
    shim_nh_poskey, shim_nhbell, shim_doprev_message, shim_yn_function,
    shim_getlin, shim_get_ext_cmd, shim_number_pad, shim_delay_output,
#ifdef CHANGE_COLOR
    (void (*)(int, long, int)) 0,
#ifdef MAC
    (void (*)(int)) 0, (short (*)(winid, char *)) 0,
#endif
    (char *(*)(void)) 0,
#endif
    shim_start_screen, shim_end_screen, shim_outrip,
    genl_preference_update, genl_getmsghistory, genl_putmsghistory,
    genl_status_init, genl_status_finish, genl_status_enablefield,
    genl_status_update,
    genl_can_suspend_no,
};

#endif /* SHIM_GRAPHICS */
