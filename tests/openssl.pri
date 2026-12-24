# 可选 OpenSSL 探测：与 launcher.pro 保持一致，缺失时 credentials.cpp
# 通过 __has_include 降级为「凭据持久化不可用」，而不阻塞构建。
OPENSSL_AVAILABLE = 0
packagesExist(libcrypto): OPENSSL_AVAILABLE = 1
packagesExist(openssl): OPENSSL_AVAILABLE = 1
exists($$[QT_INSTALL_HEADERS]/openssl/evp.h): OPENSSL_AVAILABLE = 1
exists(/usr/include/openssl/evp.h): OPENSSL_AVAILABLE = 1
exists(/usr/local/include/openssl/evp.h): OPENSSL_AVAILABLE = 1
equals(OPENSSL_AVAILABLE, 1) {
    unix: LIBS += -lcrypto
    win32-msvc: LIBS += libcrypto.lib
    win32-g++|win32-clang-g++: LIBS += -lcrypto
}
