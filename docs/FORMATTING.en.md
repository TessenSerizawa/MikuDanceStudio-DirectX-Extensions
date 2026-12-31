# Source formatting

[中文](FORMATTING.md) | English | [日本語](FORMATTING.ja.md)

The `.clang-format` file in the root uses four-space indentation, 100 columns and braces on the same line throughout. Include order, comment text and string literals are left alone so that Windows header dependencies and the bytes of the original text do not change. `.gitattributes` fixes these sources to LF, which keeps Git's line ending conversion on Windows from causing repeated formatting errors.

VS Code uses the clang-format of the Microsoft C/C++ extension (`ms-vscode.cpptools`) and formats C/C++ files automatically when they are saved. `.inc` is associated with C++. The repository shares only `.vscode/settings.json` and the extension recommendations; other personal IDE files remain ignored.

Run these in the project root:

```powershell
# Format sources under include/mikudancestudio and src (including .inc)
python scripts/format_sources.py

# Check only; return a nonzero exit code on formatting violations
python scripts/format_sources.py --check
```

The script prefers the clang-format shipped with the VS Code C/C++ extension, then looks in PATH and in the C++ Clang tools of Visual Studio. The configuration works with clang-format 19 and later. If different machines must produce exactly the same output, use the same version; `--clang-format PATH` can also select the program. This round used clang-format 23.1.0 from the extension.

Only C/C++ headers, implementation files and `.inc` files in these two directories are processed. Third-party directories, resource files and `.def` export tables are not.
