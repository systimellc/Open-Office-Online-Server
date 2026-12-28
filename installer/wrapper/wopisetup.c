/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * wopisetup.c - the branded front end for the Open Office Online Server
 * installer.
 *
 * Why this exists. The installer is the MSI; it does the whole install and
 * can be run on its own. But a plain MSI can only draw Windows Installer's
 * classic grey dialogs. This program is the modern face: it collects every
 * setting in a styled wizard, then runs the MSI quietly with those settings
 * as properties
 *
 *     msiexec /i <msi> /qn /l*v <log> EXTERNALURL="..." PORT="443" ...
 *
 * and shows progress. The MSI is carried inside this .exe as a resource
 * (RCDATA "MSIFILE"); the wizard extracts it to a temp file to run it.
 *
 * Which MSI. The WiX package (installer/wix/Product.wxs), the one package
 * of the product. It builds the "wopisvc install" command line from the
 * PROP names in g_fields below, and test/check_projects.py fails when the
 * package, this table or wopisvc's option list drift apart. A property the
 * package does not know is dropped without a word - which is what happened
 * to most of this wizard's settings when it carried the package of the
 * Visual Studio setup project of 0.50.1, which knew eight of the
 * twenty-six. That project has been retired.
 *
 * The command line (wWinMain):
 *
 *     OpenOfficeOnlineServer.exe                  the wizard
 *     OpenOfficeOnlineServer.exe /?               every setting of the
 *                                                 package, what it stands
 *                                                 for, how lists are
 *                                                 written; how to get the
 *                                                 package out of here
 *     OpenOfficeOnlineServer.exe /extract <file>  writes the package to
 *                                                 <file>, for Endpoint
 *                                                 Configuration Manager or
 *                                                 a script (also the
 *                                                 Extract button on the
 *                                                 first page)
 *
 * (The program is built as OpenOfficeOnlineServer.exe - wopisetup.vcxproj,
 * TargetName -; /? names it by the name it was started under.)
 *
 * The explanation of each setting is the help column of g_fields: the same
 * text the package's own settings pages show (installer/wix/Options.wxs),
 * which check_projects.py compares.
 *
 * Administrator rights. The manifest asks for none (asInvoker): /? and
 * /extract need none, and a program started elevated from a console that
 * is not gets neither that console nor a redirected output - "wopisetup /?
 * > options.txt" would write nothing. The wizard asks for them itself,
 * before it shows anything: it starts itself again with the verb "runas"
 * (one UAC prompt) and ends. The msiexec it starts is then already
 * elevated: no second prompt, and Windows Installer hands every property on
 * the command line to the install - it holds back public properties that a
 * package does not mark as secure only from a caller who is not an
 * administrator.
 *
 * It holds NO install logic of its own, only the UI and the msiexec call -
 * which is why it may use the C runtime and the ordinary Win32 UI libraries
 * for formatting and wide-character text (it is not part of the service).
 * It does NOT for memory: no C memory function, as in the service. Its few
 * buffers (a command line, a path, the text of /?) come from VMSRT's
 * default zone (vm_get, vm_put: LIB$GET_VM, LIB$FREE_VM), with its guard
 * pages and the check of every block given back - up to 0.53.0 they came
 * from malloc. A structure is zeroed with LIB$MOVC5_64 (zero_out, below),
 * the routine every copy and fill of the service goes through, so the one
 * emulation of MOVC5 - with its overlap rule and its checks - is also the
 * wizard's (up to 0.52.0 it used memset). vmsrt's movc.c, vm_zone.c,
 * str.c and fatal.c are compiled into this program for them
 * (wopisetup.vcxproj).
 *
 * The look lives in one place (the BRAND_* colours and paint_frame /
 * draw_button); the settings live in one table (g_fields), each row driving
 * its control, its registry pre-fill, its msiexec property and its line in
 * /?. Adding a setting is one row - and a field on the package's pages.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "version.h"
#include "lib$routines.h"      /* LIB$MOVC5_64, LIB$GET_VM, LIB$FREE_VM, the 64-bit descriptor */
#include "stsdef.h"            /* $VMS_STATUS_SUCCESS */

/* the vendor's colours (README: Pantone 321 C and a darker shade) */
#define BRAND_RGB       RGB(0x00, 0x8c, 0x95)
#define BRAND_DARK_RGB  RGB(0x00, 0x6d, 0x75)
#define TEXT_RGB        RGB(0x20, 0x20, 0x20)
#define MUTED_RGB       RGB(0x60, 0x60, 0x60)
#define STEP_DIM_RGB    RGB(190, 225, 228)

/* the service's configuration key - where an upgrade's current settings are
 * read from to pre-fill the fields (wincfg.c uses the same path) */
#define CFG_KEY L"SOFTWARE\\Systime\\Open Office Online Server"

/* The entropy daemon's settings are not the server's: they are the values
 * of the daemon's own service key, which the daemon reads at every start
 * (base\entropyd; setup.c, entd_settings), and the fields of its page are
 * pre-filled from there. While there is no such service - after an
 * uninstallation that kept the configuration, and on a computer that had
 * 1.0.1800 to 1.0.1820 - the installation keeps them under the server's
 * key, each under "Entropyd" and its name: a field whose value the
 * daemon's key does not have is filled from there. */
#define ENTD_KEY L"SYSTEM\\CurrentControlSet\\Services\\entropyd\\Parameters"
#define ENTD_PAGE 8

/* the window: a brand band down the left, a white body to its right, a
 * button bar along the bottom. Its width is fixed; its height is at least
 * WIN_H, more where the fonts need it (layout) */
#define WIN_W 720
#define WIN_H 540
#define BAND_W 220
#define BODY_X (BAND_W + 28)
#define BAR_H 60
#define TITLE_TOP 24

/* F_LIST is a text field too; /? says of it that it is a list, whose
 * entries are separated by semicolons (and the package's pages show the
 * rule next to it) */
enum { F_TEXT, F_LIST, F_NUM, F_BOOL };

typedef struct {
    const wchar_t *prop;   /* the MSI property / wopisvc option, upper-case */
    const wchar_t *reg;    /* the registry value to pre-fill from: of the
                              server's key, or - on the entropy daemon's
                              page - of the daemon's (ENTD_KEY)             */
    const wchar_t *label;  /* shown with the control                        */
    int kind;              /* F_TEXT, F_LIST, F_NUM (digits only), F_BOOL   */
    int page;              /* which wizard page it belongs to (1..8)        */
    int dflt;              /* F_BOOL only: checked (1) or not (0) while the
                              registry holds no value, i.e. on a first
                              installation - see below                      */
    const wchar_t *help;   /* what the setting stands for, for /? - word for
                              word the help text of its field on the
                              package's settings pages (Options.wxs)        */
} field;

/* The settings, in display order. Pages 1..8 collect them; page 0 is the
 * welcome, page 9 the summary, page 10 the progress/finish. A handful of
 * rows per page so none scrolls. Page 8 is not the server's: it holds the
 * options of the entropy daemon (entropyd.exe, base\entropyd), which the
 * package installs as a service of its own - every option the daemon has
 * on Windows (its option to feed the kernel's pool has no Windows).
 *
 * The last column, for the checkboxes. A text or number field can be left
 * empty, and empty means "keep what is set, or take the default" - wopisvc
 * decides. A checkbox cannot be empty: it is passed as 1 or 0, and wopisvc
 * writes what it is given. So on a first installation, when the registry
 * has nothing to pre-fill it from, the box has to START as the server's
 * default, or clicking straight through the wizard would install another
 * server than "msiexec /i ... /qn" does. The defaults are those of
 * wopisvc install (setup.c: the three sandbox restrictions on, the optional
 * features off). Without this column every box started unchecked - and a
 * first installation through the wizard switched the worker's sandbox off. */
static const field g_fields[] = {
    { L"EXTERNALURL", L"ExternalUrl", L"External URL (empty: this computer's name)", F_TEXT, 1, 0,
      L"The address users and WOPI hosts reach this server at: https:// and the name, no path "
      L"(https://oos.contoso.com). Empty on a first installation: https:// and this computer's DNS "
      L"name." },
    { L"INTERNALURL", L"InternalUrl", L"Internal URL (optional)", F_TEXT, 1, 0,
      L"A second address, for hosts in the internal network (the net zone internal-https); the "
      L"certificate must carry this name too. none removes it." },
    { L"PORT", L"Port", L"HTTPS port", F_NUM, 1, 0,
      L"The TCP port the server takes its requests on. Default: 443." },
    { L"ALLOWEDHOSTS", L"AllowedHosts", L"Allowed WOPI hosts (semicolon-separated)", F_LIST, 2, 0,
      L"The domains of the hosts that may open documents here (SharePoint, Exchange, Skype for "
      L"Business), each with its subdomains: contoso.com;fabrikam.net. Empty on a first "
      L"installation: this computer's domain." },
    { L"ONLINEVIEWERHOSTS", L"OnlineViewerHosts", L"Online Viewer hosts (optional, semicolon-separated)", F_LIST, 2, 0,
      L"The web and file servers whose documents may be opened by their address (Online Viewers): "
      L"contoso.com;fileserver01. Off until set; none turns them off again." },
    { L"VIEWERHTTP", L"OnlineViewersAllowHttp", L"Allow documents from http:// addresses", F_BOOL, 2, 0,
      L"Also documents from plain http:// addresses, unencrypted. Off: no http:// addresses." },
    { L"CERTHASH", L"CertThumbprint", L"Certificate thumbprint (empty: self-signed)", F_TEXT, 3, 0,
      L"The thumbprint (40 hexadecimal digits; blanks may stay) of a certificate with its private "
      L"key in the computer's store LocalMachine\\My. Empty on a first installation: a self-signed "
      L"certificate." },
    { L"CERTHOST", L"CertBindingHost", L"Certificate host (recorded by the installation)", F_TEXT, 3, 0,
      L"The host name the installation bound the certificate for, recorded so that an uninstallation "
      L"can remove the binding. Leave it empty." },
    { L"EDITING", L"EnableEditing", L"Allow editing documents in the browser", F_BOOL, 4, 0,
      L"Documents of the formats that can be saved - .docx, .docm, .odt, .xlsx and .ods - can be "
      L"edited in the browser. Everything else stays view-only." },
    { L"BROADCAST", L"EnableBroadcast", L"Allow Skype for Business presentations", F_BOOL, 4, 0,
      L"PowerPoint's present and attend actions: the slides shown to the attendees of a meeting." },
    { L"ONENOTE", L"EnableOneNote", L"Show OneNote notebooks (read-only)", F_BOOL, 4, 0,
      L"Announces OneNote to the hosts and shows notebooks read-only. On SharePoint, remove the "
      L"binding and make it again afterwards." },
    { L"ONENOTEEDIT", L"EnableOneNoteEditing", L"Edit the text of OneNote notebooks (test)", F_BOOL, 4, 0,
      L"Test: text changed in the view is saved. Needs editing and OneNote." },
    { L"READING", L"ReadingViewDocuments", L"Reading-view documents at once (0 = off)", F_NUM, 4, 0,
      L"How many documents may be open in the reading view at once (0 to 256), each with a "
      L"LibreOffice of its own; beyond that a PDF is shown. 0 turns it off. Default: 16." },
    { L"LODIR", L"LibreOfficeProgramDir", L"LibreOffice program dir (empty: auto)", F_TEXT, 5, 0,
      L"The program folder of LibreOffice (C:\\Program Files\\LibreOffice\\program). Empty: found "
      L"through LibreOffice's own registry entry." },
    { L"WORKBOOKLODIR", L"WorkbookLibreOfficeProgramDir", L"LibreOffice for workbooks (optional)", F_TEXT, 5, 0,
      L"The program folder of a second LibreOffice that edits workbooks and shows presentations, "
      L"where the first draws none (LibreOffice 25.8 and later on Windows)." },
    { L"FONTSDIR", L"FontsDir", L"Extra fonts directory (optional)", F_TEXT, 5, 0,
      L"Font files every worker gets; the installation also adds them to the fonts of Windows. Only "
      L"administrators should be able to write to it. Default: fonts in the data folder." },
    { L"FONTALIASES", L"FontAliases", L"Font aliases, From=To (optional, semicolon-separated)", F_LIST, 5, 0,
      L"Fonts that are drawn with other fonts, as From=To: Helvetica=Arial;Calibri=Carlito." },
    { L"MAXFILEMB", L"MaxFileSizeMB", L"Largest document (MB)", F_NUM, 6, 0,
      L"Larger documents are refused. Default: 100." },
    { L"MAXSESSIONS", L"MaxSessions", L"Most sessions at once", F_NUM, 6, 0,
      L"Online Viewer sessions have a quarter of them. Default: 500." },
    { L"EDITMEM", L"EditWorkerMemoryMB", L"Edit worker memory (MB)", F_NUM, 6, 0,
      L"The limit of the worker that holds a document for a whole editing session; when it is "
      L"reached, the session ends. Default: 2048." },
    { L"EDITTIMEOUT", L"EditTimeoutSec", L"Reply time of an edit worker (s)", F_NUM, 6, 0,
      L"The longest wait for one reply of an edit worker (three times as long for loading); a worker "
      L"that misses it is ended, and its session with it. Default: 60." },
    { L"LOGDIR", L"LogDirectory", L"Log folder, one of its own (empty: default)", F_TEXT, 6, 0,
      L"A folder for the logs alone, written in full (D:\\Logs\\OOS); it gets the access rights of the "
      L"data folder in place of its own. Default: logs in the data folder." },
    { L"LOGRETENTIONDAYS", L"LogRetentionDays", L"Days of rotated logs to keep (0 = forever)", F_NUM, 6, 0,
      L"How many days the log of an earlier day is kept (0 to 3650); 0 keeps them all. Default: 30." },
    { L"LOWIL", L"SandboxLowIntegrity", L"Run the worker at low integrity", F_BOOL, 7, 1,
      L"The worker that reads the documents runs at low integrity. Keep it on." },
    { L"MITIGATIONS", L"SandboxMitigations", L"Apply process mitigations", F_BOOL, 7, 1,
      L"Windows' process mitigation policies are applied to the worker. Keep it on." },
    { L"SIDS", L"SandboxRestrictedSids", L"Restrict the worker token", F_BOOL, 7, 1,
      L"The worker reaches its own job folder and what every local user may read - not the log, "
      L"other jobs, the proof keys or other workers. Keep it on." },
    { L"STARTURLS", L"StartPageUrls", L"Start-page reservations (recorded by the installation)", F_LIST, 7, 0,
      L"The start-page addresses the installation reserved with HTTP.sys, recorded so that it can "
      L"release them again. Leave it empty." },
    { L"ENTROPYDCREDIT", L"Credit", L"Entropy credited per jitter sample (quarter bits)", F_NUM, 8, 0,
      L"What the entropy daemon credits each sample of the processor's timing jitter with, in "
      L"quarter bits (1 to 30). At its start it measures this computer and does not start if it "
      L"finds less. Default: 4, one bit." },
    { L"ENTROPYDRDSEED", L"Rdseed", L"Mix in the processor's RDSEED", F_BOOL, 8, 1,
      L"The processor's own random number generator is mixed in where it has one. It only adds: the "
      L"jitter alone carries the full strength. Off: not used." },
    { L"ENTROPYDRESEED", L"ReseedEvery", L"Requests between two reseeds", F_NUM, 8, 0,
      L"The daemon's generator is seeded anew from fresh jitter after so many requests (1 to 65536). "
      L"1: before every request, which is prediction resistance. Default: 1." },
    { L"ENTROPYDLOGREQUESTS", L"LogRequests", L"Log every request to the daemon", F_BOOL, 8, 0,
      L"Each request becomes an event of the Application log, with the asking program's process id. "
      L"Off: the first request and an hourly count." },
    { L"ENTROPYDNTP", L"NtpServer", L"NTP servers (optional, up to four, semicolon-separated)", F_LIST, 8, 0,
      L"Up to four time servers, best stratum-1 clocks, asked every 64 seconds: their differences to "
      L"this clock and to each other are mixed in, never credited. none removes them." },
    { L"ENTROPYDPIPE", L"Pipe", L"Pipe name (empty: entropyd)", F_TEXT, 8, 0,
      L"The name of the pipe programs ask the daemon at, below \\\\.\\pipe\\ - letters, digits, full "
      L"stops, hyphens and underscores. A program has to be told another name. Default: entropyd." },
};
#define NFIELDS ((int) (sizeof g_fields / sizeof g_fields[0]))
#define FIRST_PAGE 0
#define READY_PAGE 9
#define PROGRESS_PAGE 10
#define NPAGES 11

static const wchar_t *const g_titles[NPAGES] = {
    L"Open Office Online Server", L"Server addresses", L"WOPI hosts", L"Certificate", L"Features",
    L"LibreOffice and fonts", L"Limits and logging", L"Sandbox and start page", L"Random numbers",
    L"Ready to install", L"Installing",
};
static const wchar_t *const g_subtitles[NPAGES] = {
    L"A WOPI server for SharePoint, Exchange and Skype for Business.",
    L"How browsers and hosts reach this server.",
    L"Which hosts may open documents here.",
    L"The TLS certificate for HTTPS. Empty makes a self-signed one.",
    L"What this server offers.",
    L"Where LibreOffice and extra fonts are.",
    L"Resource limits and the log files. A field left empty keeps the current value.",
    L"How tightly the document worker is confined, and the start-page reservations.",
    L"The entropy daemon (entropyd), installed as a service of its own. A field left empty keeps the current value.",
    L"Review and install. The Windows Installer package applies the settings.",
    L"Please wait while the package installs.",
};

/* widgets and resources */
static HWND g_main, g_edit[NFIELDS], g_back, g_next, g_cancel, g_extract, g_status, g_progress;
static int g_row[NFIELDS];                 /* each field's row within its page */
static HFONT g_font, g_font_h1, g_font_h2, g_font_band;
static int g_page = FIRST_PAGE;
static volatile int g_installing = 0;

/* The heights of the body, measured from the fonts once at the start
 * (layout): a text is as high as Windows draws it with its font, not as a
 * number that fitted one font on one screen - before 1.0.1390 the title, a
 * subtitle of two lines and the labels' lower parts (g, p, y) were cut off */
static int g_line;          /* a line of g_font                                 */
static int g_title_h;       /* the page title, g_font_h1                        */
static int g_sub_top;       /* the subtitle below it                            */
static int g_body_top;      /* the first field: below the longest subtitle      */
static int g_edit_h;        /* an edit box                                      */
static int g_row_h;         /* a field: its label, its box, the gap below       */
static int g_win_h;         /* the client area: the fullest page and the bar    */
#define WM_INSTALL_DONE (WM_APP + 1)
static wchar_t g_logpath[MAX_PATH];

/* control ids */
#define ID_BACK 1001
#define ID_NEXT 1002
#define ID_CANCEL 1003
#define ID_EXTRACT 1004

/* ---- the embedded MSI -------------------------------------------------- */
/*
* Function: write_embedded_msi
*
* Description: write the embedded MSI (RCDATA "MSIFILE") to path - to drop it
*              in TEMP for the install, and to hand it to the admin (the
*              Extract button, /extract). ERROR_SUCCESS, or the Windows error
*              that stopped it. A file that could not be written completely is
*              deleted again: a cut-off package left under the name the admin
*              chose would look like the package.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       path       wchar_t *  const           IN
*
* Side effects: Writes files, pipes or devices (WriteFile).
*               Creates, moves or deletes files and directories (DeleteFileW).
*               Opens or creates files (CreateFileW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Returns the Windows error; deletes a partial file
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD write_embedded_msi(const wchar_t *path)
{
    HRSRC r = FindResourceW(NULL, L"MSIFILE", RT_RCDATA);
    HGLOBAL h;
    void *p;
    DWORD n, wrote = 0, err = ERROR_SUCCESS;
    HANDLE f;
    if (!r) return ERROR_RESOURCE_DATA_NOT_FOUND;
    h = LoadResource(NULL, r);
    if (!h) return ERROR_RESOURCE_DATA_NOT_FOUND;
    p = LockResource(h);
    n = SizeofResource(NULL, r);
    if (!p || !n) return ERROR_RESOURCE_DATA_NOT_FOUND;
    f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    if (!WriteFile(f, p, n, &wrote, NULL)) err = GetLastError();
    else if (wrote != n) err = ERROR_WRITE_FAULT;
    /* the data reaches the disk when the handle is closed: a full disk
     * can show only there */
    if (!CloseHandle(f) && err == ERROR_SUCCESS) err = GetLastError();
    if (err != ERROR_SUCCESS) DeleteFileW(path);
    return err;
}

/* ---- formatting into a fixed buffer ------------------------------------- */
/*
* Function: fmt_w
*
* Description: _snwprintf with the two things it leaves to its caller: it
*              writes NO terminating NUL when the text fills the buffer exactly
*              or had to be cut, and it reports a cut only by a negative result
*              that is easy not to look at. A path built that way into a
*              MAX_PATH buffer from a long %TEMP% would be an unterminated
*              string handed to CreateFile and CreateProcess. fmt_w returns 1
*              only when the whole text and its NUL are in out; otherwise out
*              is made empty and the result is 0, so a caller that goes on
*              anyway works on an empty string, never on one without an end.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       out        wchar_t *  -               IN/OUT
*       cch        size_t     -               IN
*       format     wchar_t *  const           IN
*       ...        ...        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int fmt_w(wchar_t *out, size_t cch, const wchar_t *format, ...)
{
    va_list ap;
    int n;
    if (!cch) return 0;
    va_start(ap, format);
    n = _vsnwprintf(out, cch, format, ap);
    va_end(ap);
    if (n < 0 || (size_t) n >= cch) { out[0] = 0; return 0; }
    return 1;
}

/* ---- clearing memory ---------------------------------------------------- */
/*
* Function: zero_out
*
* Description: Zeroes the n bytes of the structure at p - a Win32 structure
*              before its fields are set, as the API asks of a caller - with
*              LIB$MOVC5_64: a source of length 0 and the fill byte 0, MOVC5's
*              pure fill, the structure described by a 64-bit descriptor. The
*              descriptors are filled in field by field: an initialiser of the
*              whole structure may itself become a memset call without
*              optimisation. The status is not looked at: p is the address of a
*              structure of this program and n its size, and the only refusals
*              - a null address, a range past the end of the address space -
*              write nothing.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          void *    -               IN/OUT
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-07  Bruli       Claude       New (memset replaced by LIB$MOVC5_64)
*
* Copyright: (C) Bruli, 2026
*
*/
static void zero_out(void *p, size_t n)
{
    static const char zero = 0;
    struct dsc64$descriptor none, d;
    none.dsc64$w_mbo = d.dsc64$w_mbo = 1;
    none.dsc64$b_dtype = d.dsc64$b_dtype = DSC$K_DTYPE_T;
    none.dsc64$b_class = d.dsc64$b_class = DSC$K_CLASS_S;
    none.dsc64$l_mbmo = d.dsc64$l_mbmo = -1;
    none.dsc64$q_length = 0;
    none.dsc64$pq_pointer = NULL;
    d.dsc64$q_length = (uint64_t) n;
    d.dsc64$pq_pointer = (char *) p;
    (void) lib$movc5_64(&none, &zero, &d);
}

/*
* Function: vm_get
*
* Description: n bytes of memory from VMSRT's default zone (LIB$GET_VM), not
*              from the heap of the C runtime: a buffer of the wizard comes
*              from where every allocation of the service comes from, behind a
*              guard page, and its end is checked when it is given back
*              (vm_put). NULL if there is no memory - or if n is 0 or more than
*              LIB$GET_VM's int takes; every caller asks for 128 KB at the
*              most.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: the wizard's buffers from a VMSRT zone instead of malloc
*
* Copyright: (C) Bruli, 2026
*
*/
static void *vm_get(size_t n)
{
    int len = (int) n;
    void *p = NULL;
    if (n == 0 || n > 0x7FFFFFFFu || !$VMS_STATUS_SUCCESS(lib$get_vm(&len, &p, NULL))) p = NULL;
    return p;
}

/*
* Function: vm_put
*
* Description: Gives the buffer p of n bytes back to VMSRT's default zone
*              (LIB$FREE_VM) - n is the size vm_get was asked for, which
*              LIB$FREE_VM checks against the block. NULL is nothing to give
*              back. A block whose end was written over ends the process with
*              VMSRT's report (%VRT-F-BADTAGVAL): it is a fault of this
*              program, as it would be of the service; the status is not looked
*              at.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          void *    -               IN/OUT
*       n          size_t    -               IN
*
* Side effects: Can give the memory of p back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: the wizard's buffers back to a VMSRT zone instead of free
*
* Copyright: (C) Bruli, 2026
*
*/
static void vm_put(void *p, size_t n)
{
    int len = (int) n;
    if (p) (void) lib$free_vm(&len, &p, NULL);
}

/* the codes this wizard reports in place of an exit code of msiexec, when
 * it did not get as far as starting it (shown on the finish page) */
#define SETUP_E_EXTRACT  0xE0000001u   /* the embedded package could not be written   */
#define SETUP_E_MEMORY   0xE0000002u   /* no memory for the command line              */
#define SETUP_E_TEMPPATH 0xE0000003u   /* %TEMP% is missing or too long for a path    */
#define SETUP_E_TOOLONG  0xE0000004u   /* the settings do not fit one command line    */

/* ---- registry pre-fill ------------------------------------------------- */
/*
* Function: reg_read
*
* Description: one value of the key key as text; empty if absent. A REG_DWORD
*              is shown as its decimal digits so a number field reads "443"
*              (the counts and switches are stored as DWORDs). Returns 1 if the
*              value exists, 0 if it does not (or is of another type, or longer
*              than the buffer: out is empty then, too) - the checkboxes need
*              to tell "not set" from "set to 0".
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       key        wchar_t *  const           IN
*       name       wchar_t *  const           IN
*       out        wchar_t *  -               OUT
*       cch        DWORD      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-23  Bruli       Claude       Any key: the server's, and the entropy daemon's service key
*
* Copyright: (C) Bruli, 2026
*
*/
static int reg_read(const wchar_t *key, const wchar_t *name, wchar_t *out, DWORD cch)
{
    DWORD sz = cch * (DWORD) sizeof(wchar_t), dw = 0;
    out[0] = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, NULL, out, &sz) == ERROR_SUCCESS)
        return 1;
    out[0] = 0;                 /* a failed call leaves the buffer undefined */
    sz = sizeof dw;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_DWORD, NULL, &dw, &sz) == ERROR_SUCCESS) {
        /* ten digits at most; the buffers passed here hold 1024 characters */
        return fmt_w(out, cch, L"%lu", (unsigned long) dw);
    }
    return 0;
}

/*
* Function: prefill
*
* Description: Fills the wizard's fields with the settings of an existing
*              installation, as the registry has them; a check box without a
*              setting gets the server's default. The entropy daemon's fields
*              are filled from the daemon's key, and from what the server's key
*              keeps for it where that has no such value (ENTD_KEY).
*
* Parameters:
*
*       None
*
* Side effects: Changes the console, the desktop or windows (SendMessageW,
*               SetWindowTextW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-23  Bruli       Claude       The entropy daemon's fields from its own key (its settings moved there)
*
* Copyright: (C) Bruli, 2026
*
*/
static void prefill(void)
{
    int i;
    for (i = 0; i < NFIELDS; i++) {
        wchar_t buf[1024], kept[64];
        int daemon = g_fields[i].page == ENTD_PAGE;
        int set = reg_read(daemon ? ENTD_KEY : CFG_KEY, g_fields[i].reg, buf, 1024);
        if (daemon && !set && fmt_w(kept, 64, L"Entropyd%ls", g_fields[i].reg)) set = reg_read(CFG_KEY, kept, buf, 1024);
        if (g_fields[i].kind == F_BOOL) {
            /* what is set, else the server's default (g_fields, last column) */
            int on = set ? buf[0] == L'1' : g_fields[i].dflt;
            SendMessageW(g_edit[i], BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
        } else {
            SetWindowTextW(g_edit[i], buf);
        }
    }
}

/* ---- the msiexec property list ----------------------------------------- */
/*
* Function: append_props
*
* Description: PROP="value" for every field. A checkbox yields a literal 0 or 1
*              (never empty), so "off" is written as off; text/number fields
*              pass their text, empty included, which the MSI forwards as PROP=
*              -> wopisvc keeps/defaults (Product.wxs). A quote inside a value
*              is doubled per MSI rules so a path or hosts list with spaces or
*              ';' survives.
*
*              Returns 0 if a property does not fit the command line. The
*              install is then not started at all: a property left out would
*              not fail it - wopisvc would keep or default that setting, and
*              the administrator would be told the install succeeded with a
*              value other than the one typed.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       cmd        wchar_t *  -               IN/OUT
*       cch        size_t     -               IN
*
* Side effects: Changes the console, the desktop or windows (SendMessageW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int append_props(wchar_t *cmd, size_t cch)
{
    size_t used = wcslen(cmd);
    int i;
    for (i = 0; i < NFIELDS; i++) {
        /* val: a field's text; esc: the same with every quote doubled, so
         * twice the size */
        wchar_t val[1024], esc[2048];
        int a = 0, b = 0, n;
        val[0] = 0;
        if (g_fields[i].kind == F_BOOL) {
            val[0] = SendMessageW(g_edit[i], BM_GETCHECK, 0, 0) == BST_CHECKED ? L'1' : L'0';
            val[1] = 0;
        } else {
            /* GetWindowTextW cuts a longer text at the buffer without a
             * word; a setting passed on shortened is a different setting,
             * so the length is asked for first and too long is an error */
            if (GetWindowTextLengthW(g_edit[i]) > 1023) return 0;
            GetWindowTextW(g_edit[i], val, 1024);
        }
        /* b + 2 <= 2047: room for a doubled quote and, after the loop, the NUL */
        while (val[a] && b + 2 <= 2047) { if (val[a] == L'"') esc[b++] = L'"'; esc[b++] = val[a++]; }
        esc[b] = 0;
        if (val[a]) return 0;                       /* the value did not fit its escaped form */
        /* straight to the end of the command line, with what is left of it
         * as the bound - no second buffer and no strcat */
        if (used >= cch) return 0;
        n = _snwprintf(cmd + used, cch - used, L" %ls=\"%ls\"", g_fields[i].prop, esc);
        if (n < 0 || (size_t) n >= cch - used) { cmd[used] = 0; return 0; }
        used += (size_t) n;
    }
    return 1;
}

/* ---- the install thread ------------------------------------------------ */
/*
* Function: install_thread
*
* Description: run msiexec and report the exit code to the window. On its own
*              thread so the wizard keeps painting while the package installs.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       arg        LPVOID    -               IN
*
* Side effects: Changes g_logpath.
*               Starts, ends or controls processes and jobs (CreateProcessW).
*               Changes the console, the desktop or windows (PostMessageW).
*               Through append_props, write_embedded_msi: writes files, pipes
*               or devices; creates, moves or deletes files and directories;
*               opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       write_embedded_msi returns an error code
*   2026-12-12  Bruli       Claude       Its buffer from a VMSRT zone (vm_get, vm_put), no longer from malloc
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD WINAPI install_thread(LPVOID arg)
{
    wchar_t tmp[MAX_PATH], msi[MAX_PATH], sys[MAX_PATH], *cmd;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = (DWORD) -1, tn;
    (void) arg;
    /* GetTempPathW returns the length without the NUL, 0 on failure, and a
     * length ABOVE the buffer's when it did not fit - tmp is then not
     * written. Both package and log name must fit MAX_PATH behind it. */
    tn = GetTempPathW(MAX_PATH, tmp);
    if (tn == 0 || tn >= MAX_PATH ||
        !fmt_w(msi, MAX_PATH, L"%lsWopiServerSetup.msi", tmp) ||
        !fmt_w(g_logpath, MAX_PATH, L"%lsWopiServerSetup.log", tmp)) {
        g_logpath[0] = 0;
        PostMessageW(g_main, WM_INSTALL_DONE, 0, (LPARAM) SETUP_E_TEMPPATH);
        return 0;
    }
    if (write_embedded_msi(msi) != ERROR_SUCCESS) {
        PostMessageW(g_main, WM_INSTALL_DONE, 0, (LPARAM) SETUP_E_EXTRACT);
        return 0;
    }
    /* 32768 characters: the longest command line CreateProcess takes */
    cmd = (wchar_t *) vm_get(32768 * sizeof(wchar_t));
    if (!cmd) { PostMessageW(g_main, WM_INSTALL_DONE, 0, (LPARAM) SETUP_E_MEMORY); return 0; }
    /* msiexec by its full System32 path, never the bare name: this process
     * is elevated, so a planted msiexec.exe on PATH or in a working
     * directory must not be what runs. /qn: no MSI UI - this wizard is the
     * UI; /l*v: a full log, named on the finish page so a failed install
     * can be read */
    {
        UINT sn = GetSystemDirectoryW(sys, MAX_PATH);
        /* no guessed "C:\Windows\System32" when the call fails: an elevated
         * process does not start a program from a path it made up */
        if (sn == 0 || sn >= MAX_PATH ||
            !fmt_w(cmd, 32768, L"\"%ls\\msiexec.exe\" /i \"%ls\" /qn /norestart /l*v \"%ls\"", sys, msi,
                   g_logpath) ||
            !append_props(cmd, 32768)) {
            vm_put(cmd, 32768 * sizeof(wchar_t));
            PostMessageW(g_main, WM_INSTALL_DONE, 0, (LPARAM) SETUP_E_TOOLONG);
            return 0;
        }
    }
    zero_out(&si, sizeof si);
    si.cb = sizeof si;
    zero_out(&pi, sizeof pi);
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    vm_put(cmd, 32768 * sizeof(wchar_t));
    PostMessageW(g_main, WM_INSTALL_DONE, 0, (LPARAM) code);
    return 0;
}

/*
* Function: do_extract
*
* Description: the Extract button: save the embedded MSI where the admin wants
*              it, for ECM or a scripted install
*
* Parameters:
*
*       None
*
* Side effects: Through write_embedded_msi: writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       write_embedded_msi returns an error code
*
* Copyright: (C) Bruli, 2026
*
*/
static void do_extract(void)
{
    wchar_t path[MAX_PATH];
    OPENFILENAMEW ofn;
    fmt_w(path, MAX_PATH, L"%ls", L"WopiServerSetup.msi");   /* the name the dialog proposes */
    zero_out(&ofn, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_main;
    ofn.lpstrFilter = L"Windows Installer package (*.msi)\0*.msi\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"msi";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (GetSaveFileNameW(&ofn)) {
        int ok = write_embedded_msi(path) == ERROR_SUCCESS;   /* write once, then report */
        MessageBoxW(g_main, ok ? L"The installer package was saved."
                    : L"The package could not be saved.", L"Extract",
                    MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONERROR));
    }
}

/* ---- pages ------------------------------------------------------------- */

/*
* Function: show_page
*
* Description: Shows page page of the wizard: its fields and the buttons that
*              belong to it (Extract on the first page, Install on the last,
*              Close while installing), and repaints the window.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       page       int       -               IN
*
* Side effects: Changes g_page.
*               Changes the console, the desktop or windows (EnableWindow,
*               InvalidateRect, SetWindowTextW, ShowWindow).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void show_page(int page)
{
    int i;
    g_page = page;
    for (i = 0; i < NFIELDS; i++) ShowWindow(g_edit[i], g_fields[i].page == page ? SW_SHOW : SW_HIDE);
    ShowWindow(g_extract, page == FIRST_PAGE ? SW_SHOW : SW_HIDE);
    ShowWindow(g_back, (page > FIRST_PAGE && page <= READY_PAGE) ? SW_SHOW : SW_HIDE);
    ShowWindow(g_next, page < READY_PAGE ? SW_SHOW : SW_HIDE);
    ShowWindow(g_status, page == PROGRESS_PAGE ? SW_SHOW : SW_HIDE);
    ShowWindow(g_progress, page == PROGRESS_PAGE ? SW_SHOW : SW_HIDE);
    if (page == READY_PAGE) { SetWindowTextW(g_next, L"Install"); ShowWindow(g_next, SW_SHOW); }
    else SetWindowTextW(g_next, L"Next");
    SetWindowTextW(g_cancel, page == PROGRESS_PAGE ? L"Close" : L"Cancel");
    EnableWindow(g_cancel, !g_installing);
    InvalidateRect(g_main, NULL, TRUE);
}

/*
* Function: begin_install
*
* Description: start the install: move to the progress page, spin the bar, run
*              the thread
*
* Parameters:
*
*       None
*
* Side effects: Changes g_installing.
*               Starts threads (CreateThread).
*               Changes the console, the desktop or windows (SendMessageW,
*               SetWindowTextW).
*               Through show_page: changes g_page.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void begin_install(void)
{
    g_installing = 1;
    show_page(PROGRESS_PAGE);
    SetWindowTextW(g_status, L"Installing - this can take a minute.");
    SendMessageW(g_progress, PBM_SETMARQUEE, TRUE, 30);
    CloseHandle(CreateThread(NULL, 0, install_thread, NULL, 0, NULL));
}

/* ---- painting ---------------------------------------------------------- */

/*
* Function: paint_frame
*
* Description: Paints the window into dc: the brand band with the product name
*              and the steps (the current one highlighted), and the title of
*              the current page.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       dc         HDC       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-19  Bruli       Claude       Title, subtitle and labels as high as their fonts (layout)
*
* Copyright: (C) Bruli, 2026
*
*/
static void paint_frame(HDC dc)
{
    RECT rc, t;
    HBRUSH band = CreateSolidBrush(BRAND_RGB), body = CreateSolidBrush(RGB(255, 255, 255));
    int i;
    GetClientRect(g_main, &rc);
    { RECT b = { BAND_W, 0, rc.right, rc.bottom }; FillRect(dc, &b, body); }
    { RECT b = { 0, 0, BAND_W, rc.bottom }; FillRect(dc, &b, band); }
    SetBkMode(dc, TRANSPARENT);
    /* the product name in the band */
    SetTextColor(dc, RGB(255, 255, 255));
    SelectObject(dc, g_font_band);
    t.left = 20; t.top = 28; t.right = BAND_W - 12; t.bottom = 110;
    DrawTextW(dc, L"Open Office\nOnline Server", -1, &t, DT_WORDBREAK);
    /* the steps */
    SelectObject(dc, g_font);
    for (i = 1; i <= READY_PAGE; i++) {
        int here = (i == g_page) || (i == READY_PAGE && g_page >= READY_PAGE);
        t.left = 24; t.top = 150 + (i - 1) * 28; t.right = BAND_W - 10; t.bottom = t.top + 24;
        SetTextColor(dc, here ? RGB(255, 255, 255) : STEP_DIM_RGB);
        DrawTextW(dc, g_titles[i], -1, &t, DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    /* the body heading */
    SetTextColor(dc, BRAND_DARK_RGB);
    SelectObject(dc, g_font_h1);
    t.left = BODY_X; t.top = TITLE_TOP; t.right = rc.right - 20; t.bottom = TITLE_TOP + g_title_h;
    DrawTextW(dc, g_titles[g_page], -1, &t, DT_SINGLELINE | DT_END_ELLIPSIS);
    SetTextColor(dc, MUTED_RGB);
    SelectObject(dc, g_font);
    t.left = BODY_X; t.top = g_sub_top; t.right = rc.right - 28; t.bottom = g_body_top;
    DrawTextW(dc, g_subtitles[g_page], -1, &t, DT_WORDBREAK);
    /* page 0: a sentence and the hint about Extract */
    if (g_page == FIRST_PAGE) {
        SetTextColor(dc, TEXT_RGB);
        t.left = BODY_X; t.top = g_body_top + 10; t.right = rc.right - 28; t.bottom = g_win_h - BAR_H - 10;
        DrawTextW(dc, L"This wizard configures and installs the server. "
                      L"The settings you enter are applied by the Windows Installer package it carries.\n\n"
                      L"To deploy with Endpoint Configuration Manager or a script instead, use Extract "
                      L"package to save the raw .msi; it takes the same settings as command-line properties.",
                  -1, &t, DT_WORDBREAK);
    }
    /* the labels for the current page's text fields (painted, not child
     * statics, so they hide with the page automatically) */
    SetTextColor(dc, TEXT_RGB);
    SelectObject(dc, g_font);
    for (i = 0; i < NFIELDS; i++) {
        if (g_fields[i].page != g_page || g_fields[i].kind == F_BOOL) continue;
        t.left = BODY_X; t.top = g_body_top + g_row[i] * g_row_h; t.right = rc.right - 28; t.bottom = t.top + g_line;
        DrawTextW(dc, g_fields[i].label, -1, &t, DT_SINGLELINE);
    }
    /* page 8: tell them the install uses the embedded package */
    if (g_page == READY_PAGE) {
        SetTextColor(dc, TEXT_RGB);
        t.left = BODY_X; t.top = g_body_top + 10; t.right = rc.right - 28; t.bottom = g_win_h - BAR_H - 10;
        DrawTextW(dc, L"Click Install. The server, its Windows service, the HTTPS binding and a "
                      L"certificate are set up with the settings from the previous pages.", -1, &t, DT_WORDBREAK);
    }
    DeleteObject(band);
    DeleteObject(body);
}

/*
* Function: draw_button
*
* Description: The buttons are owner-drawn so they carry the brand's colours
*              instead of the system's: the one that moves on (Next / Install)
*              is filled, darker while pressed; the others are plain.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          LPDRAWITEMSTRUCT  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void draw_button(LPDRAWITEMSTRUCT d)
{
    int primary = (d->hwndItem == g_next);
    COLORREF fill = primary ? (d->itemState & ODS_SELECTED ? BRAND_DARK_RGB : BRAND_RGB) : RGB(236, 236, 236);
    HBRUSH b = CreateSolidBrush(fill);
    wchar_t txt[32];
    FillRect(d->hDC, &d->rcItem, b);
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, primary ? RGB(255, 255, 255) : TEXT_RGB);
    SelectObject(d->hDC, g_font);
    GetWindowTextW(d->hwndItem, txt, 32);
    DrawTextW(d->hDC, txt, -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    DeleteObject(b);
}

/* ---- control creation -------------------------------------------------- */

/*
* Function: mk
*
* Description: Creates a child control of the main window: class cls, text txt,
*              style (WS_CHILD added), position, size and id; with the dialog
*              font. The window handle.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       cls        wchar_t *  const           IN
*       txt        wchar_t *  const           IN
*       style      DWORD      -               IN
*       x          int        -               IN
*       y          int        -               IN
*       w          int        -               IN
*       h          int        -               IN
*       id         int        -               IN
*
* Side effects: Changes the console, the desktop or windows (CreateWindowExW,
*               SendMessageW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static HWND mk(const wchar_t *cls, const wchar_t *txt, DWORD style, int x, int y, int w, int h, int id)
{
    HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | style, x, y, w, h, g_main, (HMENU)(INT_PTR) id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM) g_font, TRUE);
    return c;
}

/*
* Function: create_controls
*
* Description: Every control is made once, from the table of settings: a
*              field's page and its position on that page follow from its row
*              in g_fields, so adding a setting needs no layout code. Controls
*              of all pages exist at once; show_page shows the ones of the
*              current page.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_back, g_cancel, g_extract, g_next, g_progress, g_row
*               and g_status.
*               Through mk: changes the console, the desktop or windows.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-13  Bruli       Claude       The ellipsis written as \x2026: the sources hold ASCII only
*   2026-12-19  Bruli       Claude       Fields, check boxes and the bar placed by the measured heights
*
* Copyright: (C) Bruli, 2026
*
*/
static void create_controls(void)
{
    int i, rows[NPAGES];
    int by = g_win_h - BAR_H;
    /* a check box as high as a line of its text, and never lower than the
     * box Windows draws */
    int check_h = g_line + 4 > 24 ? g_line + 4 : 24;
    for (i = 0; i < NPAGES; i++) rows[i] = 0;
    for (i = 0; i < NFIELDS; i++) {
        int p = g_fields[i].page, y;
        g_row[i] = rows[p]++;
        y = g_body_top + g_row[i] * g_row_h;
        /* a text field: its label (paint_frame) a line high, the box below */
        if (g_fields[i].kind == F_BOOL)
            g_edit[i] = mk(L"BUTTON", g_fields[i].label, BS_AUTOCHECKBOX | WS_TABSTOP,
                           BODY_X, y + 4, WIN_W - BODY_X - 40, check_h, 0);
        else
            g_edit[i] = mk(L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL |
                           (g_fields[i].kind == F_NUM ? ES_NUMBER : 0),
                           BODY_X, y + g_line + 3, g_fields[i].kind == F_NUM ? 130 : WIN_W - BODY_X - 40, g_edit_h,
                           0);
    }
    g_back = mk(L"BUTTON", L"Back", BS_OWNERDRAW | WS_TABSTOP, BODY_X, by + 10, 96, 34, ID_BACK);
    g_next = mk(L"BUTTON", L"Next", BS_OWNERDRAW | WS_TABSTOP, WIN_W - 224, by + 10, 96, 34, ID_NEXT);
    g_cancel = mk(L"BUTTON", L"Cancel", BS_OWNERDRAW | WS_TABSTOP, WIN_W - 120, by + 10, 96, 34, ID_CANCEL);
    g_extract = mk(L"BUTTON", L"Extract package\x2026", BS_OWNERDRAW | WS_TABSTOP, BODY_X + 110, by + 10, 150, 34,
                   ID_EXTRACT);
    /* "Installing ...": two lines, the progress bar below them */
    g_status = mk(L"STATIC", L"", 0, BODY_X, g_body_top + 20, WIN_W - BODY_X - 40, 2 * g_line + 4, 0);
    g_progress = mk(PROGRESS_CLASSW, L"", PBS_MARQUEE, BODY_X, g_body_top + 30 + 2 * g_line, WIN_W - BODY_X - 40, 22,
                    0);
}

/* ---- window proc ------------------------------------------------------- */

/*
* Function: wnd_proc
*
* Description: The window procedure of the wizard: creates the controls and
*              fills them in on WM_CREATE, paints, colours the controls, draws
*              the buttons, and handles the buttons and the end of the install.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          HWND      -               IN
*       m          UINT      -               IN
*       wp         WPARAM    -               IN
*       lp         LPARAM    -               IN
*
* Side effects: Changes g_installing and g_main.
*               Changes the console, the desktop or windows (DestroyWindow,
*               EnableWindow, PostQuitMessage, SendMessageW, SetWindowTextW,
*               ShowWindow).
*               Through begin_install, create_controls, do_extract, prefill,
*               show_page: changes g_back, g_cancel, g_extract, g_next, g_page,
*               g_progress, g_row and g_status; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-19  Bruli       Claude       The status of a failed install as high as the body leaves
*
* Copyright: (C) Bruli, 2026
*
*/
static LRESULT CALLBACK wnd_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE:
        g_main = w;
        create_controls();
        prefill();
        show_page(FIRST_PAGE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        paint_frame(dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
        SetBkColor((HDC) wp, RGB(255, 255, 255));
        SetTextColor((HDC) wp, TEXT_RGB);
        return (LRESULT) GetStockObject(WHITE_BRUSH);
    case WM_DRAWITEM:
        draw_button((LPDRAWITEMSTRUCT) lp);
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_EXTRACT: do_extract(); return 0;
        case ID_BACK: if (g_page > FIRST_PAGE && !g_installing) show_page(g_page - 1); return 0;
        case ID_NEXT:
            if (g_installing) return 0;
            if (g_page == READY_PAGE) begin_install();
            else show_page(g_page + 1);
            return 0;
        case ID_CANCEL:
            if (g_page == PROGRESS_PAGE && !g_installing) { DestroyWindow(w); return 0; }
            if (!g_installing &&
                MessageBoxW(w, L"Stop the setup?", L"Open Office Online Server", MB_YESNO | MB_ICONQUESTION) == IDYES)
                DestroyWindow(w);
            return 0;
        }
        return 0;
    case WM_INSTALL_DONE: {
        DWORD code = (DWORD) lp;
        wchar_t msg[1024];
        g_installing = 0;
        SendMessageW(g_progress, PBM_SETMARQUEE, FALSE, 0);
        ShowWindow(g_progress, SW_HIDE);
        /* 0 and 3010 (reboot needed) are success; anything else points the
         * admin at the two logs. Windows Installer's own says which action
         * failed, and for the usual one - the "wopisvc install" it runs -
         * only that it ended with an error; WHY is the last lines of
         * install.log, which wopisvc writes in its data directory (an
         * invalid certificate thumbprint, for one). Both are named, each on
         * a line of its own. */
        if (code == 0 || code == 3010)
            _snwprintf(msg, 1024, L"Open Office Online Server is installed.%ls",
                       code == 3010 ? L"\nA restart is needed to finish." : L"");
        else if (code == SETUP_E_EXTRACT || code == SETUP_E_MEMORY || code == SETUP_E_TEMPPATH ||
                 code == SETUP_E_TOOLONG)
            /* the wizard's own reasons: Windows Installer was never
             * started, so there is no log of either kind to point at */
            _snwprintf(msg, 1024, L"The install was not started.\n\n%ls",
                       code == SETUP_E_EXTRACT  ? L"The installer package could not be written to the temporary folder."
                     : code == SETUP_E_MEMORY   ? L"There was not enough memory."
                     : code == SETUP_E_TEMPPATH ? L"The temporary folder (%TEMP%) is not set or its path is too long."
                     : L"A setting is too long, or the settings together do not fit one command line.\n"
                       L"Shorten the longest values and try again.");
        else
            _snwprintf(msg, 1024,
                       L"The install did not finish (code %lu).\n\n"
                       L"Why: the last lines of install.log in\n"
                       L"%%ProgramData%%\\Systime\\Open Office Online Server\n\n"
                       L"Windows Installer's log:\n%ls",
                       (unsigned long) code, g_logpath);
        msg[1023] = 0;              /* _snwprintf does not terminate a text it had to cut */
        /* the status text was made two lines high, for "Installing ...";
         * the progress bar below it is hidden now, so the text may have
         * the room - without it the lines that name the logs are cut off */
        SetWindowPos(g_status, NULL, 0, 0, WIN_W - BODY_X - 40, g_win_h - BAR_H - g_body_top - 30,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowTextW(g_status, msg);
        SetWindowTextW(g_cancel, L"Close");
        EnableWindow(g_cancel, TRUE);
        ShowWindow(g_cancel, SW_SHOW);
        return 0;
    }
    case WM_CLOSE:
        if (g_installing) return 0;        /* do not close mid-install */
        DestroyWindow(w);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

/* ---- the command line: /? and /extract ---------------------------------- */

/* the text /? shows, built in one buffer */
typedef struct {
    wchar_t *p;            /* the text; NUL-terminated after every tb_put   */
    size_t cap;            /* characters p holds                            */
    size_t used;           /* characters written, without the NUL           */
    int ok;                /* 0 once something did not fit                  */
} textbuf;

#define ID_TEXT 1101

/*
* Function: tb_put
*
* Description: printf into a textbuf, behind what it holds. What does not fit
*              is not written in part: the buffer keeps the text before it,
*              terminated, and ok becomes 0, so that help_text can tell a whole
*              text from a cut one.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          textbuf *  -               IN/OUT
*       format     wchar_t *  const           IN
*       ...        ...        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written for /?
*
* Copyright: (C) Bruli, 2026
*
*/
static void tb_put(textbuf *b, const wchar_t *format, ...)
{
    va_list ap;
    int n;
    if (!b->ok) return;
    va_start(ap, format);
    n = _vsnwprintf(b->p + b->used, b->cap - b->used, format, ap);
    va_end(ap);
    /* as in fmt_w: a text that had to be cut is no text - the buffer keeps
     * what fitted before it, terminated, and says so in ok */
    if (n < 0 || (size_t) n >= b->cap - b->used) {
        b->p[b->used] = 0;
        b->ok = 0;
        return;
    }
    b->used += (size_t) n;
}

/*
* Function: tb_wrap
*
* Description: appends text to a textbuf as lines of at most width characters,
*              each indented by indent, broken at blanks; a word longer than a
*              line stands on a line of its own, uncut. The help texts are
*              written as one paragraph each (g_fields), and the console and
*              the text window show them at any width.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          textbuf *  -               IN/OUT
*       text       wchar_t *  const           IN
*       indent     int        -               IN
*       width      int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written for /?
*
* Copyright: (C) Bruli, 2026
*
*/
static void tb_wrap(textbuf *b, const wchar_t *text, int indent, int width)
{
    const wchar_t *w = text;
    int col = 0;
    while (*w) {
        const wchar_t *e;
        int len;
        while (*w == L' ') w++;
        if (!*w) break;
        for (e = w; *e && *e != L' '; e++)
            ;
        len = (int) (e - w);
        /* a word that does not fit the line begins the next one; a word
         * longer than a whole line stands on a line of its own, uncut */
        if (col > 0 && col + 1 + len > width) {
            tb_put(b, L"\r\n");
            col = 0;
        }
        if (col == 0) {
            tb_put(b, L"%*ls%.*ls", indent, L"", len, w);
            col = indent + len;
        } else {
            tb_put(b, L" %.*ls", len, w);
            col += 1 + len;
        }
        w = e;
    }
    if (col > 0) tb_put(b, L"\r\n");
}

/*
* Function: exe_name
*
* Description: the name this program was started under, without its folder, for
*              the examples /? gives - the build calls it
*              OpenOfficeOnlineServer.exe, an administrator may have renamed
*              it. That name if the path cannot be read.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       out        wchar_t *  -               IN/OUT
*       cch        size_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written for /?
*   2026-12-12  Bruli       Claude       Its buffer from a VMSRT zone (vm_get, vm_put), no longer from malloc
*
* Copyright: (C) Bruli, 2026
*
*/
static void exe_name(wchar_t *out, size_t cch)
{
    wchar_t *path = (wchar_t *) vm_get(32768 * sizeof(wchar_t));
    const wchar_t *base;
    DWORD n;
    if (!fmt_w(out, cch, L"%ls", L"OpenOfficeOnlineServer.exe")) out[0] = 0;
    if (!path) return;
    n = GetModuleFileNameW(NULL, path, 32768);
    /* n == the buffer's size: the path was cut, and its end - the name -
     * is what is missing */
    if (n > 0 && n < 32768) {
        base = wcsrchr(path, L'\\');
        base = base ? base + 1 : path;
        if (*base && !fmt_w(out, cch, L"%ls", base))
            fmt_w(out, cch, L"%ls", L"OpenOfficeOnlineServer.exe");
    }
    vm_put(path, 32768 * sizeof(wchar_t));
}

/*
* Function: help_text
*
* Description: the text of /?: how the program is called, how the package is
*              extracted and installed on its own, the rule for lists, and
*              every setting of g_fields with its kind, registry value and help
*              text, by wizard page. problem, if not NULL, comes first (an
*              unknown option, /extract without a file).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          textbuf *  -               IN/OUT
*       problem    wchar_t *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: /? explains every property of the package
*   2026-12-25  Bruli       Claude       The first line names the release's label beside the number, if it has one
*
* Copyright: (C) Bruli, 2026
*
*/
static void help_text(textbuf *b, const wchar_t *problem)
{
    wchar_t me[MAX_PATH];
    int i, page = 0;
    exe_name(me, MAX_PATH);
    if (problem) tb_put(b, L"%ls\r\n\r\n", problem);
    /* The number and the release's label (a candidate's "-rc1"; nothing for
     * the release), each made wide by itself: WOPI_WIDE puts its L in front
     * of the first string only, and a wide string beside a narrow one is one
     * string to C99 and not to every compiler; two wide ones are one to all
     * of them. */
    tb_put(b, L"Open Office Online Server Setup %ls\r\n\r\n",
           WOPI_WIDE(WOPI_VERSION_STR) WOPI_WIDE(WOPI_VERSION_LABEL));
    tb_put(b, L"  %ls\r\n      the setup wizard\r\n", me);
    tb_put(b, L"  %ls /extract <file>\r\n      saves the installer package as <file>\r\n", me);
    tb_put(b, L"  %ls /?\r\n      this text\r\n\r\n", me);
    tb_wrap(b, L"The wizard asks for administrator rights, collects the settings and runs the installer package "
               L"it carries, quietly, with them. /extract and /? need no administrator rights. This text into a "
               L"file, and page by page into the command prompt:", 0, 78);
    tb_put(b, L"\r\n    %ls /? > options.txt\r\n    %ls /? | more\r\n", me, me);
    tb_put(b, L"\r\nTHE INSTALLER PACKAGE\r\n\r\n");
    tb_wrap(b, L"The installer package, a Windows Installer package (MSI), is inside this program. The button "
               L"Extract package on the first page of the wizard saves it, and so does this command:", 0, 78);
    tb_put(b, L"\r\n    start /wait %ls /extract C:\\Deploy\\WopiServerSetup.msi\r\n\r\n", me);
    tb_wrap(b, L"start /wait makes the command prompt wait for the end. The exit code (%ERRORLEVEL%) is 0 when "
               L"the package was saved, otherwise a Windows error code; a file of that name is replaced. The "
               L"package is the one of this build: the same version and the same ProductCode.", 0, 78);
    tb_put(b, L"\r\n");
    tb_wrap(b, L"The package installs on its own. Started by hand, it shows a page for each group of settings. "
               L"For Endpoint Configuration Manager or a script it takes the settings as properties on its "
               L"command line - one line:", 0, 78);
    tb_put(b, L"\r\n    msiexec /i WopiServerSetup.msi /qn /l*v C:\\Temp\\oos-install.log\r\n"
              L"        EXTERNALURL=https://oos.contoso.com ALLOWEDHOSTS=contoso.com EDITING=1\r\n\r\n");
    tb_wrap(b, L"Every property may be left out. A setting that is missing or empty keeps what is set on an "
               L"update, and takes its default on a first installation. On/off settings take 1 or 0; the "
               L"default of a first installation is named below. A value with blanks is put in double "
               L"quotes: FONTALIASES=\"Helvetica=Arial;Times=Times New Roman\".", 0, 78);
    tb_put(b, L"\r\nLISTS\r\n\r\n");
    tb_wrap(b, L"The entries of a list (marked list below) are separated by semicolons (;). Not by blanks: a "
               L"blank can be part of an entry (the font name Times New Roman). Not by colons: a colon is part "
               L"of an address (https://, a port as in :8443, an IPv6 address).", 0, 78);
    tb_put(b, L"\r\nTHE SETTINGS\r\n");
    for (i = 0; i < NFIELDS; i++) {
        const field *f = &g_fields[i];
        if (f->page != page) {
            page = f->page;
            tb_put(b, L"\r\n%ls\r\n", g_titles[page]);
        }
        if (f->kind == F_BOOL)
            tb_put(b, L"\r\n  %ls  (1 or 0, first installation %d; registry %ls)\r\n", f->prop, f->dflt, f->reg);
        else
            tb_put(b, L"\r\n  %ls  (%ls; registry %ls)\r\n", f->prop,
                   f->kind == F_NUM ? L"number" : f->kind == F_LIST ? L"list" : L"text", f->reg);
        tb_wrap(b, f->help, 6, 78);
    }
    tb_put(b, L"\r\n");
    tb_wrap(b, L"The settings are kept in the registry, under HKLM\\SOFTWARE\\Systime\\Open Office Online Server. "
               L"What an installation did, and which values it chose: install.log in "
               L"%ProgramData%\\Systime\\Open Office Online Server.", 0, 78);
}

/*
* Function: redirected_output
*
* Description: the standard output of this process if it is a file or a pipe
*              ("/? > options.txt", "/? | more"), else NULL. A program with a
*              window that is started from a console without redirection gets
*              no handle to that console, and one started from Explorer none at
*              all.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written for /? and /extract
*
* Copyright: (C) Bruli, 2026
*
*/
static HANDLE redirected_output(void)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD type;
    if (h == NULL || h == INVALID_HANDLE_VALUE) return NULL;
    type = GetFileType(h);
    return type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE ? h : NULL;
}

/*
* Function: write_utf8
*
* Description: writes text to h as UTF-8, without the NUL, until all of it is
*              written or a write fails (a pipe may take less than it is
*              given). 1 when everything was written.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       h          HANDLE     -               IN
*       text       wchar_t *  const           IN
*
* Side effects: Writes files, pipes or devices (WriteFile).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written for /? and /extract
*   2026-12-12  Bruli       Claude       Its buffer from a VMSRT zone (vm_get, vm_put), no longer from malloc
*
* Copyright: (C) Bruli, 2026
*
*/
static int write_utf8(HANDLE h, const wchar_t *text)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL), ok = 0;
    char *u;
    DWORD done = 0, wrote;
    if (n <= 1) return n == 1;                  /* nothing but the NUL */
    u = (char *) vm_get((size_t) n);
    if (!u) return 0;
    if (WideCharToMultiByte(CP_UTF8, 0, text, -1, u, n, NULL, NULL) == n) {
        /* n - 1: without the NUL. A pipe may take less than it is given;
         * the rest follows until all is written or a write fails */
        ok = 1;
        while (done < (DWORD) (n - 1)) {
            if (!WriteFile(h, u + done, (DWORD) (n - 1) - done, &wrote, NULL) || wrote == 0) { ok = 0; break; }
            done += wrote;
        }
    }
    vm_put(u, (size_t) n);
    return ok;
}

/*
* Function: say_line
*
* Description: one line of /extract's result: to the redirected output, or else
*              to the console the program was started from (attached for the
*              line, after a line break of its own, since the prompt has been
*              written already), or nowhere. Never a message box: a deployment
*              tool runs /extract where nobody could close one, and the exit
*              code says the same.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       line       wchar_t *  const           IN
*
* Side effects: Writes files, pipes or devices (WriteConsoleW).
*               Opens or creates files (CreateFileW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written for /extract
*
* Copyright: (C) Bruli, 2026
*
*/
static void say_line(const wchar_t *line)
{
    HANDLE h = redirected_output(), con;
    DWORD wrote;
    if (h) {
        write_utf8(h, line);
        write_utf8(h, L"\r\n");
        return;
    }
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    con = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (con != INVALID_HANDLE_VALUE) {
        /* the command prompt has written its prompt already: a line of our
         * own first, so that the text does not stand behind it */
        WriteConsoleW(con, L"\r\n", 2, &wrote, NULL);
        WriteConsoleW(con, line, (DWORD) wcslen(line), &wrote, NULL);
        WriteConsoleW(con, L"\r\n", 2, &wrote, NULL);
        CloseHandle(con);
    }
    FreeConsole();
}

/*
* Function: text_proc
*
* Description: The window procedure of the window that shows the text of /?:
*              the text fills it at every size, has the focus, and is shown on
*              white rather than in the grey of a read-only edit control.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          HWND      -               IN
*       m          UINT      -               IN
*       wp         WPARAM    -               IN
*       lp         LPARAM    -               IN
*
* Side effects: Changes the console, the desktop or windows (PostQuitMessage,
*               SetFocus).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written for /?
*
* Copyright: (C) Bruli, 2026
*
*/
static LRESULT CALLBACK text_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_SIZE:
        MoveWindow(GetDlgItem(w, ID_TEXT), 0, 0, LOWORD(lp), HIWORD(lp), TRUE);
        return 0;
    case WM_SETFOCUS:
        SetFocus(GetDlgItem(w, ID_TEXT));
        return 0;
    case WM_CTLCOLORSTATIC:
        /* a read-only edit control asks with this message, and would be
         * grey otherwise */
        SetBkColor((HDC) wp, RGB(255, 255, 255));
        SetTextColor((HDC) wp, TEXT_RGB);
        return (LRESULT) GetStockObject(WHITE_BRUSH);
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

/*
* Function: show_text_window
*
* Description: shows text in a window of its own - resizable, the text in a
*              read-only edit control in a fixed-pitch font, so that it can be
*              read, scrolled, selected and copied - and returns when the
*              window is closed (Escape closes it as well). 1 if it was shown,
*              0 if it could not be made.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       inst       HINSTANCE  -               IN
*       title      wchar_t *  const           IN
*       text       wchar_t *  const           IN
*       show       int        -               IN
*
* Side effects: Changes the console, the desktop or windows (CreateWindowExW,
*               DestroyWindow, SendMessageW, SetFocus, SetWindowTextW,
*               ShowWindow).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written for /?
*
* Copyright: (C) Bruli, 2026
*
*/
static int show_text_window(HINSTANCE inst, const wchar_t *title, const wchar_t *text, int show)
{
    WNDCLASSW wc;
    HWND w, e;
    HFONT mono;
    MSG msg;
    zero_out(&wc, sizeof wc);
    wc.lpfnWndProc = text_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH) (COLOR_WINDOW + 1);
    wc.lpszClassName = L"WopiSetupText";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!RegisterClassW(&wc)) return 0;
    w = CreateWindowExW(0, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 820, 700,
                        NULL, NULL, inst, NULL);
    if (!w) return 0;
    e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
                        ES_AUTOVSCROLL, 0, 0, 0, 0, w, (HMENU) (INT_PTR) ID_TEXT, inst, NULL);
    if (!e) {
        DestroyWindow(w);
        return 0;
    }
    /* fixed pitch: the lines of the text are laid out by character */
    mono = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    if (mono) SendMessageW(e, WM_SETFONT, (WPARAM) mono, FALSE);
    /* 0: as much as an edit control can hold - without it, it holds 32767
     * characters and cuts the rest off without a word */
    SendMessageW(e, EM_SETLIMITTEXT, 0, 0);
    SetWindowTextW(e, text);
    {
        RECT rc;
        GetClientRect(w, &rc);
        MoveWindow(e, 0, 0, rc.right, rc.bottom, FALSE);
    }
    ShowWindow(w, show);
    UpdateWindow(w);
    SetFocus(e);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        /* Escape closes it, as it closes a dialog */
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            DestroyWindow(w);
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (mono) DeleteObject(mono);
    return 1;
}

/*
* Function: cmd_help
*
* Description: /?, and the answer to a command line that is not understood: the
*              help text with the problem in front of it, to the redirected
*              output or in a window. ERROR_SUCCESS, or ERROR_INVALID_PARAMETER
*              when there was a problem, or the Windows error that kept the
*              text from being shown.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       inst       HINSTANCE  -               IN
*       problem    wchar_t *  const           IN
*       show       int        -               IN
*
* Side effects: Through show_text_window, write_utf8: writes files, pipes or
*               devices; changes the console, the desktop or windows.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: /?
*   2026-12-12  Bruli       Claude       Its buffer from a VMSRT zone (vm_get, vm_put), no longer from malloc
*
* Copyright: (C) Bruli, 2026
*
*/
static int cmd_help(HINSTANCE inst, const wchar_t *problem, int show)
{
    textbuf b;
    HANDLE out = redirected_output();
    int code = problem ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;
    /* the text is some 15000 characters; four times that leaves room */
    b.cap = 65536;
    b.used = 0;
    b.ok = 1;
    b.p = (wchar_t *) vm_get(b.cap * sizeof(wchar_t));
    if (!b.p) return ERROR_NOT_ENOUGH_MEMORY;
    b.p[0] = 0;
    help_text(&b, problem);
    if (!b.ok) {
        /* a text without its end would leave settings out: none at all */
        vm_put(b.p, b.cap * sizeof(wchar_t));
        return ERROR_INSUFFICIENT_BUFFER;
    }
    if (out ? !write_utf8(out, b.p) : !show_text_window(inst, L"Open Office Online Server Setup - options", b.p, show)) {
        code = (int) GetLastError();
        if (code == ERROR_SUCCESS) code = ERROR_GEN_FAILURE;
    }
    vm_put(b.p, b.cap * sizeof(wchar_t));
    return code;
}

/*
* Function: cmd_extract
*
* Description: /extract: writes the embedded package to path
*              (write_embedded_msi) and says in one line what came of it
*              (say_line). The exit code is the Windows error, ERROR_SUCCESS
*              when the package was saved - for start /wait and a deployment
*              tool.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       path       wchar_t *  const           IN
*
* Side effects: Through say_line, write_embedded_msi: writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: /extract saves the package
*
* Copyright: (C) Bruli, 2026
*
*/
static int cmd_extract(const wchar_t *path)
{
    wchar_t line[2048], why[512];
    DWORD err = write_embedded_msi(path), n;
    if (err == ERROR_SUCCESS) {
        if (!fmt_w(line, 2048, L"The installer package was saved as %ls", path))
            fmt_w(line, 2048, L"%ls", L"The installer package was saved.");
    } else {
        n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, err, 0, why, 512, NULL);
        /* the system's text ends with a line break of its own */
        while (n > 0 && (why[n - 1] == L'\r' || why[n - 1] == L'\n' || why[n - 1] == L' ')) why[--n] = 0;
        if (n == 0) why[0] = 0;
        if (!fmt_w(line, 2048, L"The installer package could not be saved as %ls: %ls (Windows error %lu)", path,
                   why, (unsigned long) err))
            fmt_w(line, 2048, L"The installer package could not be saved (Windows error %lu)", (unsigned long) err);
    }
    say_line(line);
    return (int) err;
}

/*
* Function: option_is
*
* Description: 1 if arg is the option name, written /name, -name or --name, in
*              any case; with value given, also /name:something, and value then
*              points behind the colon (NULL otherwise).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       arg        wchar_t *   const           IN
*       name       wchar_t *   const           IN
*       value      wchar_t **  const           OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written for the command line
*
* Copyright: (C) Bruli, 2026
*
*/
static int option_is(const wchar_t *arg, const wchar_t *name, const wchar_t **value)
{
    size_t n = wcslen(name);
    if (value) *value = NULL;
    if (arg[0] == L'-' && arg[1] == L'-') arg++;
    else if (arg[0] != L'/' && arg[0] != L'-') return 0;
    if (_wcsnicmp(arg + 1, name, n) != 0) return 0;
    if (arg[1 + n] == 0) return 1;
    if (value && arg[1 + n] == L':') {
        *value = arg + 2 + n;
        return 1;
    }
    return 0;
}

/*
* Function: command_line
*
* Description: carries out a command line with arguments: /? (also /h, /help),
*              /extract <file> or /extract:<file>, and anything else as an
*              unknown option (the help text, with the problem). Returns the
*              exit code, or -1 for /elevated - the mark run_elevated gives the
*              wizard it starts - which means: show the wizard.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       inst       HINSTANCE   -               IN
*       argc       int         -               IN
*       argv       wchar_t **  -               IN/OUT
*       show       int         -               IN
*
* Side effects: Through cmd_extract, cmd_help: writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; changes the console, the desktop or windows.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: /?, /extract
*
* Copyright: (C) Bruli, 2026
*
*/
static int command_line(HINSTANCE inst, int argc, wchar_t **argv, int show)
{
    const wchar_t *file;
    wchar_t problem[1024];
    if (option_is(argv[1], L"?", NULL) || option_is(argv[1], L"h", NULL) || option_is(argv[1], L"help", NULL))
        return cmd_help(inst, argc == 2 ? NULL : L"/? takes nothing after it.", show);
    if (option_is(argv[1], L"extract", &file)) {
        /* /extract <file> or /extract:<file>, and nothing else */
        if (!file && argc == 3) file = argv[2];
        else if (file && argc != 2) file = NULL;
        if (file && *file) return cmd_extract(file);
        return cmd_help(inst, L"/extract needs the file to write, as in /extract C:\\Deploy\\WopiServerSetup.msi.",
                        show);
    }
    if (argc == 2 && option_is(argv[1], L"elevated", NULL)) return -1;
    if (!fmt_w(problem, 1024, L"Unknown option: %ls", argv[1]))
        fmt_w(problem, 1024, L"%ls", L"Unknown option.");
    return cmd_help(inst, problem, show);
}

/*
* Function: is_elevated
*
* Description: 1 if this process runs with administrator rights in effect (an
*              elevated token), 0 otherwise, also when the token cannot be
*              read.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: the wizard elevates itself
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_elevated(void)
{
    HANDLE t;
    TOKEN_ELEVATION e;
    DWORD n = 0;
    int yes = 0;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) {
        if (GetTokenInformation(t, TokenElevation, &e, sizeof e, &n)) yes = e.TokenIsElevated != 0;
        CloseHandle(t);
    }
    return yes;
}

/*
* Function: run_elevated
*
* Description: starts this program again with administrator rights (the verb
*              runas: Windows asks the user) and the mark /elevated, for the
*              wizard. ERROR_SUCCESS if it was started; ERROR_CANCELLED,
*              silently, when the user said no; any other Windows error is
*              shown in a message box and returned.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       show       int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: the wizard elevates itself
*   2026-12-12  Bruli       Claude       Its buffer from a VMSRT zone (vm_get, vm_put), no longer from malloc
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_elevated(int show)
{
    wchar_t *self = (wchar_t *) vm_get(32768 * sizeof(wchar_t)), msg[512];
    SHELLEXECUTEINFOW sei;
    DWORD n, err;
    if (!self) return ERROR_NOT_ENOUGH_MEMORY;
    n = GetModuleFileNameW(NULL, self, 32768);
    if (n == 0 || n >= 32768) {
        err = n == 0 ? GetLastError() : ERROR_INSUFFICIENT_BUFFER;
        vm_put(self, 32768 * sizeof(wchar_t));
        return (int) err;
    }
    zero_out(&sei, sizeof sei);
    sei.cbSize = sizeof sei;
    /* NOASYNC: this process ends right after the call, and the start of
     * the new one must not depend on it living on */
    sei.fMask = SEE_MASK_NOASYNC;
    sei.lpVerb = L"runas";
    sei.lpFile = self;
    sei.lpParameters = L"/elevated";
    sei.nShow = show;
    if (ShellExecuteExW(&sei)) {
        vm_put(self, 32768 * sizeof(wchar_t));
        return ERROR_SUCCESS;
    }
    err = GetLastError();
    vm_put(self, 32768 * sizeof(wchar_t));
    /* "No" in the prompt: the administrator knows, nothing to report */
    if (err == ERROR_CANCELLED) return (int) err;
    if (!fmt_w(msg, 512, L"The setup needs administrator rights and could not ask for them (Windows error %lu).",
               (unsigned long) err))
        msg[0] = 0;
    MessageBoxW(NULL, msg, L"Open Office Online Server", MB_OK | MB_ICONERROR);
    return (int) err;
}

/*
* Function: ui_font
*
* Description: The wizard's font: Segoe UI of the given height and weight,
*              ClearType.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       height     int       -               IN
*       weight     int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static HFONT ui_font(int height, int weight)
{
    return CreateFontW(height, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

/*
* Function: layout
*
* Description: The heights of the body, from the fonts as Windows draws them: a
*              line of the dialog font and the title's height (their cells and
*              the leading between lines), the subtitle as high as the longest
*              of them wraps at the body's width, an edit box a line and its
*              border high, a field's row its label, its box and a gap. The
*              window is as high as its fullest page needs, and not lower than
*              WIN_H. Measured once, before the window is made: the fonts do
*              not change while it is open.
*
*              The process declares no DPI awareness (wopisetup.manifest), so
*              Windows measures and draws at 96 DPI and enlarges the whole
*              window on a screen that is set larger: these heights hold there
*              too.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_body_top, g_edit_h, g_line, g_row_h, g_sub_top,
*               g_title_h and g_win_h.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (heights from the fonts: texts were cut off)
*
* Copyright: (C) Bruli, 2026
*
*/
static void layout(void)
{
    HDC dc = GetDC(NULL);
    HGDIOBJ was;
    TEXTMETRICW tm;
    RECT r;
    int i, sub = 0, most = 0, rows[NPAGES];
    was = SelectObject(dc, g_font_h1);
    GetTextMetricsW(dc, &tm);
    g_title_h = tm.tmHeight + tm.tmExternalLeading;
    SelectObject(dc, g_font);
    GetTextMetricsW(dc, &tm);
    g_line = tm.tmHeight + tm.tmExternalLeading;
    /* the subtitle's room: the longest of them, wrapped as paint_frame
     * wraps it */
    for (i = 0; i < NPAGES; i++) {
        r.left = 0; r.top = 0; r.right = WIN_W - 28 - BODY_X; r.bottom = 0;
        DrawTextW(dc, g_subtitles[i], -1, &r, DT_WORDBREAK | DT_CALCRECT);
        if (r.bottom > sub) sub = r.bottom;
    }
    SelectObject(dc, was);
    ReleaseDC(NULL, dc);
    g_sub_top = TITLE_TOP + g_title_h + 2;
    g_body_top = g_sub_top + sub + 14;
    g_edit_h = g_line + 8;
    g_row_h = g_line + 3 + g_edit_h + 12;
    /* the page with the most fields decides the height */
    for (i = 0; i < NPAGES; i++) rows[i] = 0;
    for (i = 0; i < NFIELDS; i++) rows[g_fields[i].page]++;
    for (i = 0; i < NPAGES; i++)
        if (rows[i] > most) most = rows[i];
    g_win_h = g_body_top + most * g_row_h + 8 + BAR_H;
    if (g_win_h < WIN_H) g_win_h = WIN_H;
}

/*
* Function: wWinMain
*
* Description: The program's entry. A command line with arguments is carried
*              out by command_line (/?, /extract) and ends the program with its
*              exit code. Without, it is the wizard: without administrator
*              rights it starts itself again with them (run_elevated) and ends;
*              with them it registers the window class, creates the main window
*              with a client area of exactly WIN_W x g_win_h (layout), shows it
*              and runs the message loop. 1 if the window cannot be made, else
*              0.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       inst       HINSTANCE  -               IN
*       prev       HINSTANCE  -               IN
*       cmd        PWSTR      -               IN
*       show       int        -               IN
*
* Side effects: Changes g_font, g_font_band, g_font_h1, g_font_h2 and g_main.
*               Changes the console, the desktop or windows (CreateWindowExW,
*               ShowWindow).
*               Through command_line, layout: changes g_body_top, g_edit_h,
*               g_line, g_row_h, g_sub_top, g_title_h and g_win_h; writes
*               files, pipes or devices; creates, moves or deletes files and
*               directories; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Command line (/?, /extract); elevates itself for the wizard
*   2026-12-19  Bruli       Claude       The heights measured from the fonts first (layout)
*
* Copyright: (C) Bruli, 2026
*
*/
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    WNDCLASSW wc;
    MSG msg;
    INITCOMMONCONTROLSEX ic;
    RECT want;
    int argc = 0, code = -1, relaunched = 0;
    wchar_t **argv;
    (void) prev; (void) cmd;
    /* the command line as the C runtime would split it (cmd is the same
     * text, unsplit): /?, /extract, or the mark of the wizard's own
     * elevated start */
    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return (int) GetLastError();
    if (argc > 1) {
        code = command_line(inst, argc, argv, show);
        relaunched = code == -1;
    }
    LocalFree(argv);
    if (code != -1) return code;
    /* The wizard: with administrator rights, which the manifest does not
     * ask for (header). Without them it starts itself again, elevated, and
     * ends. Started that way and still without them - UAC switched off, and
     * an account that is no administrator - it says so instead of starting
     * itself again and again. */
    if (!is_elevated()) {
        if (!relaunched) return run_elevated(show);
        MessageBoxW(NULL, L"The setup needs administrator rights. Start it with an account that has them.",
                    L"Open Office Online Server", MB_OK | MB_ICONERROR);
        return ERROR_ELEVATION_REQUIRED;
    }
    ic.dwSize = sizeof ic;
    ic.dwICC = ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS;
    InitCommonControlsEx(&ic);
    g_font = ui_font(-16, FW_NORMAL);
    g_font_h1 = ui_font(-26, FW_SEMIBOLD);
    g_font_h2 = ui_font(-20, FW_SEMIBOLD);
    g_font_band = ui_font(-22, FW_SEMIBOLD);
    layout();
    zero_out(&wc, sizeof wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"WopiSetupWnd";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassW(&wc);
    /* size the window so its client area is exactly WIN_W x g_win_h */
    want.left = 0; want.top = 0; want.right = WIN_W; want.bottom = g_win_h;
    AdjustWindowRect(&want, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    g_main = CreateWindowExW(0, wc.lpszClassName, L"Open Office Online Server Setup",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                             CW_USEDEFAULT, CW_USEDEFAULT, want.right - want.left, want.bottom - want.top,
                             NULL, NULL, inst, NULL);
    if (!g_main) return 1;
    ShowWindow(g_main, show);
    UpdateWindow(g_main);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(g_main, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
