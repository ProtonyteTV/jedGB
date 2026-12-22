#if !defined(_WIN32) && !defined(__APPLE__)
#define _POSIX_C_SOURCE 200809L /* popen/pclose with -std=c11 */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tinyfiledialogs.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
/* iOS and Android can't launch helper programs, so they get the plain stub below */
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
#define TFD_NO_SUBPROCESS 1
#endif

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>

static char g_win_path_buffer[MAX_PATH];

const char * tinyfd_openFileDialog(
    char const * aTitle,
    char const * aDefaultPathAndFile,
    int aNumOfFilterPatterns,
    char const * const * aFilterPatterns,
    char const * aSingleFilterDescription,
    int aAllowMultipleSelects)
{
    OPENFILENAMEA ofn;
    char szFile[260] = { 0 };

    if (aDefaultPathAndFile && strlen(aDefaultPathAndFile) > 0) {
        strncpy(szFile, aDefaultPathAndFile, sizeof(szFile) - 1);
    }

    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = NULL;
    ofn.lpstrFile = szFile;
    ofn.nMaxFile = sizeof(szFile);
    ofn.lpstrFilter = "Game Boy ROMs (*.gb;*.gbc)\0*.gb;*.gbc\0All Files (*.*)\0*.*\0\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFileTitle = NULL;
    ofn.nMaxFileTitle = 0;
    ofn.lpstrInitialDir = NULL;
    ofn.lpstrTitle = aTitle;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;

    if (GetOpenFileNameA(&ofn) == TRUE) {
        strncpy(g_win_path_buffer, ofn.lpstrFile, sizeof(g_win_path_buffer) - 1);
        return g_win_path_buffer;
    }

    return NULL;
}

int tinyfd_hasNativeFileDialog(void) { return 1; }

#elif defined(TFD_NO_SUBPROCESS)

int tinyfd_hasNativeFileDialog(void) { return 0; }

const char * tinyfd_openFileDialog(
    char const * aTitle,
    char const * aDefaultPathAndFile,
    int aNumOfFilterPatterns,
    char const * const * aFilterPatterns,
    char const * aSingleFilterDescription,
    int aAllowMultipleSelects)
{
    (void)aTitle; (void)aDefaultPathAndFile; (void)aNumOfFilterPatterns;
    (void)aFilterPatterns; (void)aSingleFilterDescription; (void)aAllowMultipleSelects;
    return NULL;
}

#else

/* macOS: osascript (always present). Linux/BSD: zenity, falling back to kdialog.
   Everything is run through popen(), so there is nothing extra to link. */
static char g_posix_path_buffer[4096];

#ifndef __APPLE__
static int tfd_have_command(const char * aName)
{
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "command -v %s >/dev/null 2>&1", aName);
    return system(cmd) == 0;
}
#endif

/* 1 if openFileDialog can show a real dialog on this machine (always on macOS). */
int tinyfd_hasNativeFileDialog(void)
{
#ifdef __APPLE__
    return 1;
#else
    return tfd_have_command("zenity") || tfd_have_command("kdialog");
#endif
}

/* Wrap a string in single quotes for /bin/sh. */
static void tfd_shell_quote(char * aOut, size_t aSize, const char * aIn)
{
    size_t n = 0;
    if (aSize < 3) { if (aSize) aOut[0] = 0; return; }
    aOut[n++] = '\'';
    for (; aIn && *aIn && n + 5 < aSize; ++aIn) {
        if (*aIn == '\'') { memcpy(aOut + n, "'\\''", 4); n += 4; }
        else aOut[n++] = *aIn;
    }
    aOut[n++] = '\'';
    aOut[n] = 0;
}

const char * tinyfd_openFileDialog(
    char const * aTitle,
    char const * aDefaultPathAndFile,
    int aNumOfFilterPatterns,
    char const * const * aFilterPatterns,
    char const * aSingleFilterDescription,
    int aAllowMultipleSelects)
{
    char cmd[4096];
    char title[512];
    char defpath[1024];
    char patterns[512] = "";
    char exts[256] = "";
    char script[1024];
    char qscript[1400];
    int i;
    FILE * pipe;
    size_t len;

    (void)aAllowMultipleSelects; /* single selection only */

    tfd_shell_quote(title, sizeof(title), aTitle ? aTitle : "Open file");
    tfd_shell_quote(defpath, sizeof(defpath),
                    (aDefaultPathAndFile && aDefaultPathAndFile[0]) ? aDefaultPathAndFile : "");

    /* "*.gb" "*.gbc" -> patterns "*.gb *.gbc", exts "\"gb\",\"gbc\"" */
    for (i = 0; i < aNumOfFilterPatterns && aFilterPatterns; ++i) {
        const char * p = aFilterPatterns[i];
        const char * dot = p ? strrchr(p, '.') : NULL;
        if (!p) continue;
        if (strlen(patterns) + strlen(p) + 2 < sizeof(patterns)) {
            if (patterns[0]) strcat(patterns, " ");
            strcat(patterns, p);
        }
        if (dot && dot[1] && strlen(exts) + strlen(dot) + 4 < sizeof(exts)) {
            if (exts[0]) strcat(exts, ",");
            strcat(exts, "\"");
            strcat(exts, dot + 1);
            strcat(exts, "\"");
        }
    }

#ifdef __APPLE__
    {
        char esc_title[512];
        size_t n = 0;
        const char * t = aTitle ? aTitle : "Open file";
        for (; *t && n + 2 < sizeof(esc_title); ++t) {           /* AppleScript string escaping */
            if (*t == '"' || *t == '\\') esc_title[n++] = '\\';
            esc_title[n++] = *t;
        }
        esc_title[n] = 0;
        if (exts[0])
            snprintf(script, sizeof(script),
                     "POSIX path of (choose file with prompt \"%s\" of type {%s})", esc_title, exts);
        else
            snprintf(script, sizeof(script),
                     "POSIX path of (choose file with prompt \"%s\")", esc_title);
        tfd_shell_quote(qscript, sizeof(qscript), script);
        snprintf(cmd, sizeof(cmd), "osascript -e %s 2>/dev/null", qscript);
    }
#else
    (void)script; (void)qscript;
    if (tfd_have_command("zenity")) {
        char filter[640], qfilter[700];
        snprintf(filter, sizeof(filter), "%s | %s",
                 aSingleFilterDescription ? aSingleFilterDescription : "Files", patterns);
        tfd_shell_quote(qfilter, sizeof(qfilter), filter);
        snprintf(cmd, sizeof(cmd),
                 "zenity --file-selection --title=%s %s%s --file-filter=%s 2>/dev/null",
                 title,
                 defpath[1] != '\'' ? "--filename=" : "",
                 defpath[1] != '\'' ? defpath : "",
                 qfilter);
    } else if (tfd_have_command("kdialog")) {
        char filter[640], qfilter[700];
        snprintf(filter, sizeof(filter), "%s|%s", patterns,
                 aSingleFilterDescription ? aSingleFilterDescription : "Files");
        tfd_shell_quote(qfilter, sizeof(qfilter), filter);
        snprintf(cmd, sizeof(cmd), "kdialog --title %s --getopenfilename %s %s 2>/dev/null",
                 title, defpath[1] != '\'' ? defpath : "\"$HOME\"", qfilter);
    } else {
        fprintf(stderr, "No file dialog available: install zenity or kdialog, "
                        "or pass the ROM on the command line.\n");
        return NULL;
    }
#endif

    pipe = popen(cmd, "r");
    if (!pipe) return NULL;
    g_posix_path_buffer[0] = 0;
    if (!fgets(g_posix_path_buffer, sizeof(g_posix_path_buffer), pipe)) g_posix_path_buffer[0] = 0;
    if (pclose(pipe) != 0) return NULL;                          /* cancelled or failed */

    len = strlen(g_posix_path_buffer);
    while (len && (g_posix_path_buffer[len - 1] == '\n' || g_posix_path_buffer[len - 1] == '\r'))
        g_posix_path_buffer[--len] = 0;
    return len ? g_posix_path_buffer : NULL;
}

#endif