/*
 * uac2bind: binds the audio function of USB Audio Class 2 devices to libusbK,
 * so the UAC2-Win7 ASIO driver can open them. It does what Zadig does for one
 * device, for every UAC2 device that has no working driver, without questions.
 *
 *   uac2bind list [--all]          show the UAC2 audio functions found (--all: every USB device)
 *   uac2bind install [VID:PID] [--force] [--log file] [--pause]
 *                                  bind the UAC2 audio functions that have no working driver
 *   --verbose                      also show libwdi's own messages
 *
 * A UAC2 audio function is found by its compatible ID: interface class 1
 * (audio) with protocol 0x20 (UAC2), as Windows names it for the function's
 * interface association. A function is bound if it has no driver, or only
 * usbaudio: Windows' USB Audio Class 1 driver, which Windows 7 matches to some
 * UAC2 functions but cannot run them with ("This device cannot start", code
 * 10). Functions on any other driver, such as a vendor's or Windows 10's own
 * UAC2 driver (usbaudio2), are left alone unless --force is given. Other
 * interfaces, such as HID volume buttons, are never touched.
 *
 * The driver package is made by libwdi: a libusbK 3.0.7 INF for the device,
 * whose catalog libwdi signs with a certificate it creates on this PC and adds
 * to the machine's Root and TrustedPublisher stores. libwdi deletes the
 * certificate's private key once the catalog is signed.
 *
 * Exit codes: 0 every UAC2 function found is on libusbK; 1 an error;
 * 2 no UAC2 audio function found; 3 some were left on another driver.
 *
 * Copyright (c) 2026, Nick Shaforostov. BSD licence, see
 * LICENSE-bsd.txt. libwdi, which this links, is LGPL v3; see
 * Installer/libwdi/README.md.
 */

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <libwdi.h>

namespace {

FILE* g_log = NULL;

void Out(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	if (g_log)
	{
		va_start(ap, fmt);
		vfprintf(g_log, fmt, ap);
		va_end(ap);
		fflush(g_log);
	}
}

bool ContainsNoCase(const char* s, const char* what)
{
	if (!s)
		return false;
	std::string a(s), b(what);
	for (size_t i = 0; i < a.size(); i++) a[i] = (char)toupper((unsigned char)a[i]);
	for (size_t i = 0; i < b.size(); i++) b[i] = (char)toupper((unsigned char)b[i]);
	return a.find(b) != std::string::npos;
}

// The compatible ID of a UAC2 function: USB\Class_01&SubClass_00&Prot_20 (from the interface
// association) or USB\Class_01&SubClass_01&Prot_20 (from the AudioControl interface itself).
bool IsUac2Function(const wdi_device_info* d)
{
	return ContainsNoCase(d->compatible_id, "Class_01&") && ContainsNoCase(d->compatible_id, "Prot_20");
}

// usbaudio.sys is Windows' UAC1 driver: on a UAC2 function it never works, so it is replaced like
// no driver at all. (Windows 10's UAC2 driver is usbaudio2.sys, a different service.)
bool NoWorkingDriver(const wdi_device_info* d)
{
	return !d->driver || !_stricmp(d->driver, "usbaudio");
}

bool OnLibusbK(const wdi_device_info* d)
{
	return d->driver && !_stricmp(d->driver, "libusbK");
}

void Describe(const wdi_device_info* d)
{
	Out("  %04X:%04X", d->vid, d->pid);
	if (d->is_composite)
		Out(" interface %u", d->mi);
	Out("  %s\n      driver: %s; compatible ID: %s\n", d->desc ? d->desc : "(no name)",
		d->driver ? d->driver : "none", d->compatible_id ? d->compatible_id : "none");
}

bool IsAdmin()
{
	BOOL admin = FALSE;
	SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
	PSID group;
	if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &group))
	{
		CheckTokenMembership(NULL, group, &admin);
		FreeSid(group);
	}
	return admin != FALSE;
}

int Usage()
{
	fputs("usage: uac2bind list [--all]\n"
		"       uac2bind install [VID:PID] [--force] [--log file] [--pause]\n"
		"       --verbose shows libwdi's own messages too\n", stderr);
	return 1;
}

int List(bool all)
{
	wdi_options_create_list ocl = { 0 };
	ocl.list_all = TRUE;
	ocl.trim_whitespaces = TRUE;
	wdi_device_info* list = NULL;
	int r = wdi_create_list(&list, &ocl);
	if (r == WDI_ERROR_NO_DEVICE)
	{
		Out("no USB devices found\n");
		return 2;
	}
	if (r != WDI_SUCCESS)
	{
		Out("cannot list USB devices: %s\n", wdi_strerror(r));
		return 1;
	}
	int found = 0;
	for (wdi_device_info* d = list; d; d = d->next)
	{
		bool uac2 = IsUac2Function(d);
		if (!uac2 && !all)
			continue;
		found += uac2;
		if (all)
			Out(uac2 ? "* UAC2 audio function:\n" : "");
		Describe(d);
	}
	wdi_destroy_list(list);
	if (!found)
		Out("no UAC2 audio function found; is the device plugged in and in UAC2 mode?\n");
	return found ? 0 : 2;
}

// Empties a folder an earlier run left, so a package never shows files a newer build no longer
// makes. A file that can't be removed is left: libwdi overwrites the ones it writes.
void RemoveTree(const std::string& dir)
{
	WIN32_FIND_DATAA f;
	HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &f);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		if (!strcmp(f.cFileName, ".") || !strcmp(f.cFileName, ".."))
			continue;
		const std::string path = dir + "\\" + f.cFileName;
		if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			RemoveTree(path);
		else
			DeleteFileA(path.c_str());
	} while (FindNextFileA(h, &f));
	FindClose(h);
	RemoveDirectoryA(dir.c_str());
}

int Install(unsigned vid, unsigned pid, bool force)
{
	if (!IsAdmin())
	{
		Out("installing a driver needs administrator rights: run uac2bind as administrator\n");
		return 1;
	}
	wdi_options_create_list ocl = { 0 };
	ocl.list_all = TRUE;
	ocl.trim_whitespaces = TRUE;
	wdi_device_info* list = NULL;
	int r = wdi_create_list(&list, &ocl);
	if (r != WDI_SUCCESS && r != WDI_ERROR_NO_DEVICE)
	{
		Out("cannot list USB devices: %s\n", wdi_strerror(r));
		return 1;
	}

	char temp[MAX_PATH];
	GetTempPathA(sizeof(temp), temp);
	int found = 0, bound = 0, already = 0, skipped = 0, failed = 0;
	for (wdi_device_info* d = list; d; d = d->next)
	{
		if (!IsUac2Function(d) || ((vid || pid) && (d->vid != vid || d->pid != pid)))
			continue;
		found++;
		Describe(d);
		if (OnLibusbK(d))
		{
			Out("      already on libusbK\n");
			already++;
			continue;
		}
		if (!NoWorkingDriver(d) && !force)
		{
			Out("      left on %s (--force replaces it)\n", d->driver);
			skipped++;
			continue;
		}

		char dir[MAX_PATH];
		sprintf_s(dir, "%suac2bind\\%04X_%04X_%02X", temp, d->vid, d->pid, d->mi);
		wdi_options_prepare_driver opd = { 0 };
		opd.driver_type = WDI_LIBUSBK;
		opd.vendor_name = (char*)"UAC2-Win7";
		const char* inf = "uac2win7.inf";
		if (d->driver)
			Out("      replacing %s\n", d->driver);
		Out("      preparing a libusbK driver package in %s\n", dir);
		RemoveTree(dir);
		r = wdi_prepare_driver(d, dir, inf, &opd);
		if (r == WDI_SUCCESS)
		{
			wdi_options_install_driver oid = { 0 };
			oid.pending_install_timeout = 120000;
			Out("      installing it (this can take a minute)\n");
			r = wdi_install_driver(d, dir, inf, &oid);
		}
		if (r == WDI_SUCCESS)
		{
			Out("      bound to libusbK\n");
			bound++;
		}
		else
		{
			Out("      failed: %s\n", wdi_strerror(r));
			failed++;
		}
	}
	if (list)
		wdi_destroy_list(list);

	if (!found)
	{
		Out("no UAC2 audio function found; is the device plugged in and in UAC2 mode?\n");
		return 2;
	}
	Out("%d UAC2 audio function(s): %d bound now, %d already on libusbK, %d left on another driver, %d failed\n",
		found, bound, already, skipped, failed);
	if (failed)
		return 1;
	return skipped ? 3 : 0;
}

} // namespace

int main(int argc, char** argv)
{
	if (argc < 2)
		return Usage();
	const char* cmd = argv[1];
	bool all = false, force = false, pause = false, verbose = false;
	unsigned vid = 0, pid = 0;
	for (int i = 2; i < argc; i++)
	{
		const char* a = argv[i];
		if (!strcmp(a, "--all")) all = true;
		else if (!strcmp(a, "--force")) force = true;
		else if (!strcmp(a, "--pause")) pause = true;
		else if (!strcmp(a, "--verbose")) verbose = true;
		else if (!strcmp(a, "--log") && i + 1 < argc)
		{
			if (fopen_s(&g_log, argv[++i], "w") || !g_log)
				fprintf(stderr, "cannot write %s\n", argv[i]);
		}
		else if (sscanf_s(a, "%x:%x", &vid, &pid) == 2) {}
		else return Usage();
	}

	// Device names come from libwdi in UTF-8.
	DWORD mode;
	if (GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode))
		SetConsoleOutputCP(CP_UTF8);
	wdi_set_log_level(verbose ? WDI_LOG_LEVEL_INFO : WDI_LOG_LEVEL_ERROR);

	int rc;
	if (!strcmp(cmd, "list"))
		rc = List(all);
	else if (!strcmp(cmd, "install"))
		rc = Install(vid, pid, force);
	else
		return Usage();

	if (g_log)
		fclose(g_log);
	if (pause)
	{
		printf("\nPress Enter to close this window.");
		getchar();
	}
	return rc;
}
