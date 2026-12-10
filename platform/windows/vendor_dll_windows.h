/**************************************************************************/
/*  vendor_dll_windows.h                                                  */
/**************************************************************************/
/* Concept Engine: loads a vendor SDK DLL (NVIDIA Streamline, AMD         */
/* FidelityFX) from the executable's folder only, after a signature       */
/* check, with the file held open so it can't be swapped between the      */
/* check and the load. Header-only, so each optional module can use it    */
/* without a build change. Windows only: include it from code inside      */
/* #ifdef WINDOWS_ENABLED.                                                */
/**************************************************************************/

#pragma once

#include "core/os/os.h"
#include "core/string/ustring.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <cwchar>

namespace VendorDLL {

enum Status {
	STATUS_LOADED,
	STATUS_NOT_FOUND,
	STATUS_UNTRUSTED,
	STATUS_LOAD_FAILED,
};

// Signature check of the DLL at p_path. p_file is a read handle to that same file, held open without write or
// delete sharing until the DLL is loaded, so the check and the load see the same bytes.
typedef bool (*VerifyFn)(const wchar_t *p_path, HANDLE p_file);

// Loads p_file_name from the executable's folder, never from the current directory or PATH, if it passes p_verify.
// Its own dependencies resolve from that folder and System32 only. nullptr on failure; r_status says why.
inline HMODULE load_next_to_executable(const char *p_file_name, VerifyFn p_verify, Status &r_status) {
	r_status = STATUS_NOT_FOUND;
	const String exe_dir = OS::get_singleton()->get_executable_path().get_base_dir();
	if (exe_dir.is_empty() || p_verify == nullptr) {
		return nullptr;
	}
	const Char16String wpath = exe_dir.path_join(String(p_file_name)).replace_char('/', '\\').utf16();
	const wchar_t *path = (const wchar_t *)wpath.get_data();

	// No FILE_SHARE_WRITE or FILE_SHARE_DELETE: while this handle is open nobody can rewrite, rename or replace the file.
	HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		const DWORD err = GetLastError();
		r_status = (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) ? STATUS_NOT_FOUND : STATUS_LOAD_FAILED;
		return nullptr;
	}
	HMODULE mod = nullptr;
	if (!p_verify(path, file)) {
		r_status = STATUS_UNTRUSTED;
	} else {
		mod = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
		r_status = mod != nullptr ? STATUS_LOADED : STATUS_LOAD_FAILED;
	}
	CloseHandle(file);
	return mod;
}

// Authenticode: the signature is valid and trusted by Windows, AND the signing certificate's subject name is one of
// p_subjects (a valid signature from anybody else is refused). The bytes behind p_file are checked, not the path.
// wintrust.dll and crypt32.dll are loaded from System32 only.
inline bool is_authenticode_signed_by(const wchar_t *p_path, HANDLE p_file, const wchar_t *const *p_subjects, int p_subject_count) {
	typedef LONG(WINAPI * PfnWinVerifyTrust)(HWND, GUID *, LPVOID);
	typedef CRYPT_PROVIDER_DATA *(WINAPI * PfnProvDataFromStateData)(HANDLE);
	typedef CRYPT_PROVIDER_SGNR *(WINAPI * PfnGetProvSignerFromChain)(CRYPT_PROVIDER_DATA *, DWORD, BOOL, DWORD);
	typedef CRYPT_PROVIDER_CERT *(WINAPI * PfnGetProvCertFromChain)(CRYPT_PROVIDER_SGNR *, DWORD);
	typedef DWORD(WINAPI * PfnCertGetNameStringW)(PCCERT_CONTEXT, DWORD, DWORD, void *, LPWSTR, DWORD);

	HMODULE wintrust = LoadLibraryExW(L"wintrust.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	HMODULE crypt32 = LoadLibraryExW(L"crypt32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	PfnWinVerifyTrust verify = nullptr;
	PfnProvDataFromStateData prov_data_fn = nullptr;
	PfnGetProvSignerFromChain signer_fn = nullptr;
	PfnGetProvCertFromChain cert_fn = nullptr;
	PfnCertGetNameStringW name_fn = nullptr;
	if (wintrust != nullptr && crypt32 != nullptr) {
		verify = (PfnWinVerifyTrust)(void *)GetProcAddress(wintrust, "WinVerifyTrust");
		prov_data_fn = (PfnProvDataFromStateData)(void *)GetProcAddress(wintrust, "WTHelperProvDataFromStateData");
		signer_fn = (PfnGetProvSignerFromChain)(void *)GetProcAddress(wintrust, "WTHelperGetProvSignerFromChain");
		cert_fn = (PfnGetProvCertFromChain)(void *)GetProcAddress(wintrust, "WTHelperGetProvCertFromChain");
		name_fn = (PfnCertGetNameStringW)(void *)GetProcAddress(crypt32, "CertGetNameStringW");
	}

	bool trusted = false;
	if (verify != nullptr && prov_data_fn != nullptr && signer_fn != nullptr && cert_fn != nullptr && name_fn != nullptr) {
		WINTRUST_FILE_INFO file_info = {};
		file_info.cbStruct = sizeof(WINTRUST_FILE_INFO);
		file_info.pcwszFilePath = p_path;
		file_info.hFile = p_file;
		GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
		WINTRUST_DATA data = {};
		data.cbStruct = sizeof(WINTRUST_DATA);
		data.dwUIChoice = WTD_UI_NONE;
		data.fdwRevocationChecks = WTD_REVOKE_NONE;
		data.dwUnionChoice = WTD_CHOICE_FILE;
		data.dwStateAction = WTD_STATEACTION_VERIFY;
		data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
		data.pFile = &file_info;
		if (verify(nullptr, &policy, &data) == ERROR_SUCCESS) {
			// The leaf certificate of the primary signer: its subject is the company that signed the file.
			CRYPT_PROVIDER_DATA *prov = prov_data_fn(data.hWVTStateData);
			CRYPT_PROVIDER_SGNR *signer = prov != nullptr ? signer_fn(prov, 0, FALSE, 0) : nullptr;
			CRYPT_PROVIDER_CERT *cert = signer != nullptr ? cert_fn(signer, 0) : nullptr;
			wchar_t name[256] = {};
			if (cert != nullptr && cert->pCert != nullptr && name_fn(cert->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, 256) > 1) {
				for (int i = 0; i < p_subject_count && !trusted; i++) {
					trusted = wcscmp(name, p_subjects[i]) == 0;
				}
			}
		}
		data.dwStateAction = WTD_STATEACTION_CLOSE;
		verify(nullptr, &policy, &data);
	}
	if (crypt32 != nullptr) {
		FreeLibrary(crypt32);
	}
	if (wintrust != nullptr) {
		FreeLibrary(wintrust);
	}
	return trusted;
}

} // namespace VendorDLL
