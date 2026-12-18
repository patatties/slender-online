// Slender Online mod logging (own code).
#pragma once
#include <windows.h>
#include <string>

void LogInit(const wchar_t* path);
void LogShutdown();
void Log(const char* fmt, ...);
void LogW(const wchar_t* fmt, ...);
bool LogActive();

std::string WideToUtf8(const wchar_t* w);
std::string WideToUtf8(const std::wstring& w);
