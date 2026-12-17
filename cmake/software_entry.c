/*
 * PROJECT:     LiberNT Mesa software drivers
 * LICENSE:     MIT
 * PURPOSE:     Keep WGL process and thread notifications local to the WGL ICD
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <windows.h>

#ifdef MESA_WGL_ENTRY
__declspec(dllimport) BOOL WINAPI MesaSwWglMain(HINSTANCE, DWORD, LPVOID);
#endif

BOOL WINAPI
DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
#ifdef MESA_WGL_ENTRY
   return MesaSwWglMain(instance, reason, reserved);
#else
   return TRUE;
#endif
}
