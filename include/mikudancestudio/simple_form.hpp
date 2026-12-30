// A small modal form: labelled text fields, lists and check boxes with OK / Cancel.
#pragma once

#include <Windows.h>

#include <string>
#include <vector>

namespace mikudancestudio {

struct FormField {
    enum class Kind { Text, List, Check, Note };
    Kind kind = Kind::Text;
    std::wstring label;
    std::wstring text;               // Text: value
    std::vector<std::wstring> items; // List
    int choice = 0;                  // List: index, Check: 0 or 1
};

// False when cancelled.  The fields then keep their values.
bool AskForm(HWND owner, const wchar_t* title, std::vector<FormField>* fields, bool english);

} // namespace mikudancestudio
