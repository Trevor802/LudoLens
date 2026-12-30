#pragma once
#include "hook/hook.h"

namespace lens::unreal {

// The functions behind those of Unreal, and the interpreter of Blueprints, all have the form
//   void (UObject* context, FFrame& stack, void* result)
// On x86 only their form as member functions is known, which is that of old versions.
// One of these runs in place of a hooked one. hook::Frame::argument() then leads to:
enum Slot { Context, Stack, Result, Code, Slots };  // Code: where the byte code was when the call began

hook::MakeDetour relay();

// For x86: a member function without a result that takes three pointers. hook::Frame::argument() leads to these, then to the object.
hook::MakeDetour member_relay();

// FFrame, which has been the same in all versions up to here.
constexpr std::size_t kNode = sizeof(void*) == 8 ? 16 : 8, kObject = kNode + sizeof(void*), kCode = kObject + sizeof(void*), kLocals = kCode + sizeof(void*);

}  // namespace lens::unreal
