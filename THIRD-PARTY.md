# Other software

The [MIT License](LICENSE.md) covers everything in this repository except the two patches named below. The build downloads the projects in this table, which keep their own licences. A 32Silicon app that you build contains compiled code from them, so their terms apply too if you pass it on.

| Project | Version | Used for | Licence |
|---|---|---|---|
| [libstdcxx](https://github.com/apple-oss-distributions/libstdcxx) | 104.1 | C++ library for 32-bit and 64-bit programs | GPL 2 or later with the GCC runtime exception |
| [libc++ and libc++abi](https://github.com/llvm/llvm-project) | 8.0.1 | C++ exceptions, and the newer C++ library, for 32-bit programs | University of Illinois/NCSA or MIT |
| [libunwind](https://github.com/apple-oss-distributions/libunwind) | 35.4 | Stack unwinding for 32-bit programs | Apple Public Source License 2.0 |
| [libc++, libc++abi, libunwind and compiler-rt](https://github.com/llvm/llvm-project) | 22.1.8 | C++ library, exceptions and calculations for 64-bit programs | Apache 2.0 with LLVM exceptions |
| [libffi](https://github.com/libffi/libffi) | 3.8.3 | Calls that 64-bit programs put together while they run | MIT |
| [glslang](https://github.com/KhronosGroup/glslang) | vulkan-sdk-1.4.357.0 | Reading OpenGL shaders | BSD 3-Clause, BSD 2-Clause, MIT, Apache 2.0 and others, see its `LICENSE.txt` |
| [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) | vulkan-sdk-1.4.357.0 | Writing Metal shaders | Apache 2.0 |
| [FFmpeg](https://github.com/FFmpeg/FFmpeg) | n9.1 | Sorenson Video and QDesign Music | LGPL 2.1 or later |
| [Python](https://www.python.org/downloads/release/python-235/) | 2.3.5 | The Python 2.3 of Mac OS X, for 32-bit programs with scripts | Python Software Foundation License; some parts have other open licences |
| [Python](https://www.python.org/downloads/release/python-2718/) | 2.7.18 | The Python 2.5 to 2.7 of Mac OS X, for 32-bit programs with scripts | Python Software Foundation License; some parts have other open licences |
| [OpenSSL](https://github.com/openssl/openssl) | 0.9.7m and 0.9.8zh | The libcrypto and libssl of Mac OS X, for 32-bit programs | OpenSSL License and SSLeay License |
| [SQLite](https://sqlite.org) | 3.55.0 | The libsqlite3 of Mac OS X, for 32-bit programs | Public domain |
| [libxml2](https://gitlab.gnome.org/GNOME/libxml2) | 2.9.14 | The libxml2 of Mac OS X, for 32-bit programs | MIT |

This product includes software developed by the OpenSSL Project for use in the OpenSSL Toolkit (http://www.openssl.org/). This product includes cryptographic software written by Eric Young (eay@cryptsoft.com). This product includes software written by Tim Hudson (tjh@cryptsoft.com).

`src/oldcodecs/*.patch` change FFmpeg and are under FFmpeg's licence, LGPL 2.1 or later. FFmpeg's decoders are built into a library of their own, `liboldcodecs.dylib`, with FFmpeg's licence beside it, so that you can replace it with your own build.

The app on the releases page has these licences in `Contents/Resources/Licences`. `Python.txt` and `Python 2.7.txt` there have the notices of every part of Python, among them the RSA Data Security, Inc. MD5 Message-Digest Algorithm and Expat. The source code of FFmpeg, libstdcxx, libunwind and Python that it was built from is attached to the same release.

32Silicon is not made or endorsed by Apple, Valve or the makers of any program it runs. Their names and trademarks belong to them.
