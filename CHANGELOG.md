# Changelog

## 0.2.0

- Added C#, Kotlin, Go, Rust, PHP and Ruby.
- Fixed: under tox, 0.1 reported `passed` although tox had removed the settings. If you ran 0.1 with tox, run it again.
- Fixed: a build that broke only in one country went unnoticed if some test already failed at home.
- Go and Gradle results reused from an earlier run no longer count as a pass when the command is hidden behind `make` or a script.
- Commands that start with `docker`, `podman` and similar tools are refused, because the settings stop at the container.

## 0.1.0

- First version: Java, JavaScript, TypeScript, Python, C and C++ on Linux.
