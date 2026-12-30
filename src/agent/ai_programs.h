#pragma once
#include <windows.h>

#include <string>

// The AI programs on this computer: where they are, what they are started with, and how to sign in.
namespace lens {

enum class AiKind { Claude, Codex };

namespace programs {

std::wstring variable(const wchar_t* name);
std::wstring find(AiKind kind);  // empty if it is not installed

// Claude Code prefers an API key in the environment to the subscription that the user has signed in with.
// Whether there are both, so that the user can choose. Codex goes by how the user has signed in.
bool has_both(AiKind kind);
// The variables for the program, as CreateProcessW takes them: without such a key if there is a subscription, unless `use_key`.
std::wstring environment(AiKind kind, bool use_key);

// Opens a window in which the program itself signs the user in, with the browser. LudoLens sees nothing of the account.
// The handle ends together with it; null if it could not be opened.
HANDLE sign_in(AiKind kind, const std::wstring& program);

}  // namespace programs
}  // namespace lens
