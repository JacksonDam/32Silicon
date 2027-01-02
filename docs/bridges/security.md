# Security framework bridges

These bridges cover the Security functions the generator leaves out (see [`generator.md`](generator.md)): Authorization Services, the keychain calls with attribute lists or untyped content, Secure Transport I/O and cipher arrays, CSSM, and the `Sec…` accessors that hand out CSSM structures and handles. They live in `src/bridge/security*.c` and register after the generated bridges, so they replace generated entries with the same name.

| File | Family |
|---|---|
| `security.c` | tracking of guest blocks handed out, `sec_symbol`, registration |
| `security_auth.c` | Authorization Services |
| `security_keychain.c` | keychain attribute lists, content, attribute info, import/export, callbacks |
| `security_ssl.c` | Secure Transport |
| `security_cssm.c` | the CSSM conversion engine: structure descriptors, layouts, handles, memory functions |
| `security_cssm_api.c` | the CSSM and MDS functions, as a signature table over the engine |
| `security_objects.c` | CSSM accessors of certificates, keys, policies, trusts, accesses, keychains and items |
| `security_data.c`, `security_data.h` | data symbols: `CSSMOID_…`, `gGuid…`, `kSec…` strings |

## Authorization Services

- An `AuthorizationRef` is an opaque host object behind a guest handle (`handle_for_opaque`), as the generated `AuthorizationFree` and `AuthorizationCopyPrivilegedReference` already expect.
- `AuthorizationItemSet` is 8 bytes on the guest (`count`, `items`), `AuthorizationItem` 16 (`name`, `valueLength`, `value`, `flags`). Input sets are rebuilt on the host with pointers into guest memory. A set the host returns is copied into one guest block (header, items, then names and values) and the host set is freed at once. `AuthorizationFreeItemSet` frees only blocks it handed out; any other non-NULL pointer answers `errAuthorizationInvalidSet` (the host would `free()` it), and NULL answers success as the host does.
- `AuthorizationExternalForm` is 32 bytes on both sides and passes through.
- **Prompting.** `AuthorizationCreate` and `AuthorizationCopyRights` pass the program's flags on, so macOS asks for an administrator password when a program asks for rights that need one. Headless runs never prompt: a call that allows interaction and extends or preauthorizes a non-empty right set runs with `kAuthorizationFlagInteractionAllowed` cleared. If the host then answers `errAuthorizationInteractionNotAllowed`, which means it would have asked for a password, the guest gets `errAuthorizationDenied`, and the first refusal in a program is written to its log. Everything the host can grant without a password (rights with an `allow` rule, credentials passed in the environment, an empty right set) is forwarded.
- **Tools with administrator rights.** `AuthorizationExecuteWithPrivileges` hands the tool to macOS's function of that name. An i386 tool is started as `/usr/bin/env` with the settings a child program needs, the runtime and the tool's arguments, since no environment can be given. It writes no log file, which would belong to root.
- authd identifies its client by opening the client's executable. It cannot open one on the external volume this repository lives on, and answers `errAuthorizationInternal` to every call from such a process, natively too (a native probe copied there fails the same way). `security_auth.c` therefore checks the authd-dependent results inside the program and skips them, with a note on stderr, when authd refuses; run from a copy of the runtime on an internal disk, the whole block runs and matches the native values.

## Keychain

- `SecKeychainAttribute` is 12 bytes on the guest (`tag`, `length`, `data`), `SecKeychainAttributeList` 8, `SecKeychainAttributeInfo` 12 with identical `UInt32` tag and format arrays.
- **Content the host allocates** (passwords from `SecKeychainFind…Password`, data and attribute values from `SecKeychainItemCopyContent`, lists from `SecKeychainItemCopyAttributesAndData`, `SecKeychainAttributeInfoForItemID`) is copied into guest memory and the host copy freed with the matching host call right away. The guest copies are tracked: `SecKeychainItemFreeContent`, `SecKeychainItemFreeAttributesAndData` and `SecKeychainFreeAttributeInfo` free what was handed out and ignore anything else (answering `noErr`).
- `SecKeyImportExportParameters` is 32 bytes on the guest (four CF objects) and is rebuilt on the host.
- **Callbacks.** `SecKeychainAddCallback` gets one libffi closure per guest function, kept for the run, so `SecKeychainRemoveCallback`, which names only the function, finds the same closure. `SecKeychainCallbackInfo` (16 bytes on the guest) is copied into guest memory for the call, with the item and keychain as borrowed CF handles; the user context passes through unchanged. A guest function never registered is `errSecInvalidCallback`, as the host answers.
- **User interaction.** `SecKeychainSetUserInteractionAllowed` is per process on the host (a second process does not see the change). In headless runs the bridge turns it off once before the first keychain call that could prompt, keeps the guest's own setting for `SecKeychainGetUserInteractionAllowed`, and never passes `true` to the host.
- `SecKeychainCreate` with `promptUser`, `SecKeychainUnlock` without a password, and `SecKeychainItemExport`/`Import` with `kSecKeySecurePassphrase` bring up SecurityAgent even with interaction turned off. When interaction is off or the run is headless they answer `errSecInteractionNotAllowed` without calling the host; otherwise they are forwarded.
- `SecKeychainSetDomainDefault` and `SecKeychainSetDomainSearchList` are forwarded for `kSecPreferencesDomainUser`. The system, common and dynamic domains are machine-wide and answer `errSecWrPerm`.
- `SecItemCopyMatching` for a certificate whose subject has "Apple Root CA" in it leaves out "Apple Root CA - G2" and "- G3", which came in 2014. Programs from before that take the first or the last certificate they get, and today's order is G3, the one they mean, G2. A search for one of the newer two finds it.
- `SecKeychainCreate` does not add the new keychain to the search list on this host (checked natively and in every test run).

## Secure Transport

- The host calls `SSLReadFunc`/`SSLWriteFunc` with the connection the context holds and no context. Each context therefore gets a host record that is the host-side connection: it holds the guest's connection value and I/O functions. `SSLSetIOFuncs` installs host entry points and makes the record the connection; `SSLSetConnection` stores the guest's value in the record; `SSLGetConnection` gives it back. The entry points copy the host buffer into guest memory (and back for reads) and pass a guest `size_t` cell. Records are found by context; a record whose context no longer holds it as its connection (the address was reused) is reset.
- `SSLCipherSuite` is `UInt32` on i386 and `uint16_t` on the arm64 host (`uint32_t` on x86_64), so cipher arrays are converted element by element.
- `SSLGetPeerID` and `SSLGetDiffieHellmanParams` return pointers into the context; the bytes are copied into guest memory once per context and value, and the copy is replaced when the value changes.
- `SSLGetPeerCertificates` is a stub on the host that answers `unimpErr`. The bridge follows the 10.6 header instead: it builds the array from `SSLCopyPeerTrust`, retains each certificate once more (the caller releases the array and each element), and answers `noErr` with NULL when there is no peer trust.
- `SSLRead`/`SSLWrite` widen `processed`; the data buffers are guest memory.
- **Errors and states.** The host answers `errSSLXCertChainInvalid` for every certificate it refuses; `SSLHandshake` evaluates the peer's trust again and gives the 10.6 header's error (`errSSLUnknownRootCert`, `errSSLNoRootCert`, `errSSLHostNameMismatch`, `errSSLCertExpired`, …). A failed handshake leaves the state `kSSLAborted`, a server knows whether its client sent a certificate, `SSLCopyPeerCertificates` without one is `noErr` with NULL, and a certificate set after the handshake began is `errSecBadReq`.
- The host still applies today's rules to server certificates, also to those under a root the program names itself: a long-lived certificate issued after mid 2019 is refused, which 10.6 would accept.

## CSSM

### Structures

`security_cssm.c` describes every CSSM, X.509, CE and Apple TP structure the API passes, about a hundred, as a list of fields of these kinds:

| Kind | Guest | Host | Conversion |
|---|---|---|---|
| `U8`, `U16`, `U32`, `FIXED` | same | same | copied (GUIDs, dates, key headers, `CSSM_STRING`s) |
| `SIZE` | 4 | 8 | `CSSM_SIZE`, widened and clamped |
| `HANDLE` | 4 | 8 | `CSSM_HANDLE` and its aliases, through guest handles |
| `BYTES`, `STR`, `U32S` | 4 | 8 | pointers to bytes, with the count in a named sibling field |
| `PTR`, `ARRAY` | 4 | 8 | one or a counted array of another structure |
| `INLINE`, `UNION` | — | — | embedded structures; a union's variant is chosen from a sibling field |
| `FUNC` + context | 4 + 4 | 8 + 8 | a callback and its context (below) |
| `CTX` | 4 | 8 | opaque pointers: guest memory as is, host pointers as opaque handles |
| `TYPED` | 8 | 16 | a `CSSM_DATA` whose bytes are a structure chosen by an OID field |
| `LIST` | 12 | 24 | `CSSM_LIST`, its linked elements converted and `Tail` recomputed |

Guest layouts are computed from the kinds with i386 rules (4-byte alignment for 64-bit fields); host layouts are computed the same way with LP64 rules and checked at startup against `offsetof` and `sizeof` from the host headers, so a wrong field list fails loudly (`security: … host offset …`). The computed guest layouts of all 99 structures were checked once against clang's i386 record layouts from the 10.6 SDK: every size and every field offset matched.

### Ownership

- **Guest to host**: the host gets scratch copies whose leaf pointers (`Data`, strings, arrays of words) point straight into guest memory. Each converted container is remembered with its guest address.
- **Host to guest, in place**: for in/out parameters (`CSSM_DATA_PTR` outputs, keys, attribute data), a host container the bridge itself built is written back into the guest's own structure; leaves the host allocated through the guest's memory functions are already in guest memory and pass by address.
- **New results the guest frees** (`CSSM_CL_CertDescribeFormat`'s OIDs, `CSSM_CL_CertGetKeyInfo`'s key, `CSSM_TP_CertGroupConstruct`'s group, verify-result evidence): guest-layout copies are allocated with the module's allocator, which is the guest's own when the guest attached the module, and the host-layout containers are freed with it.
- **Results a free call takes back** (`CSSM_CL_CertGetAllFields` and `CSSM_CL_FreeFields`, field values and `CSSM_CL_FreeFieldValue`, unique records and `CSSM_DL_FreeUniqueRecord`, `CSSM_GetContext` and `CSSM_FreeContext`, name lists and `CSSM_DL_FreeNameList`): the host structure is kept, and the guest copy (in `gmalloc` memory) is recorded as a bundle under its guest address. The free call hands the host structure back to the host and frees the guest copy. A pointer that is not a bundle is a no-op answering `CSSM_OK` (`CSSM_FreeContext` answers `CSSMERR_CSSM_INVALID_POINTER`). Unique records found in a bundle are passed to the DL as the host originals.
- **Pointers into a host object** (`SecCertificateGetSubject`, `SecKeyGetCSSMKey`, `SecTrustGetResult`'s status chain, …): copied into guest memory and freed when the object dies (`cf_free_with_object`).
- In/out structures are written back whatever the result, since the TP fills verify evidence even when verification fails; pointer outputs are written only on success.

### Memory functions and handles

- `CSSM_ModuleAttach` and `MDS_Initialize` get host memory functions that call the guest's `malloc_func`/`free_func`/`realloc_func`/`calloc_func` with its `AllocRef`, so everything the module allocates for the guest is guest memory from the guest's allocator. A host `free` of a pointer outside guest memory is ignored. The module handle is remembered with its allocator.
- `CSSM_GetAPIMemoryFunctions` answers the guest's own functions for modules the guest attached. Modules Security attached itself (the handles `SecKeychainGetCSPHandle`, `SecKeyGetCSPHandle`, `SecCertificateGetCLHandle` and friends return) allocate with Security's allocator in host memory: results are copied into `gmalloc` memory, which the guest's `free` releases, and those modules report runtime-provided guest memory functions over `gmalloc`. `CSSM_FreeKey` on such a module gets a host `malloc` copy of the key data, since the module frees it with its own allocator.
- Host handles are 64-bit pointer-like values (`0x10050ded5` in a native probe), so every `CSSM_HANDLE` goes through guest handles in both directions, inside structures too (`CSSM_DL_DB_HANDLE`, ACL entry handles, base certificates). `CSSM_CC_HANDLE` is 64-bit on both sides and passes as is. Field-query results handles remember their OID so that `CSSM_CL_…GetNext…FieldValue` can type the value.

### Values typed by an OID

`CSSM_FIELD` values and `CSSM_CL_…FieldValue` results are structures for some OIDs. A black-box probe of the Apple CL (every field of a test certificate, by length) shows which: the `…CStruct` names, keys, signatures and certificates, the validity times (`CSSM_X509_TIME`), the algorithm identifiers, `CSSMOID_CSSMKeyStruct` (`CSSM_KEY`), and every extension OID, whose value is a `CSSM_X509_EXTENSION` in parsed form. The SPKI and the extension are both 48 bytes on the host, so values are typed by OID, never by size. A value is converted only when its length is the structure's size; anything else passes as bytes.

Parsed extension values are converted for subject and authority key identifiers, key usage, basic constraints, alternative names, extended key usage, certificate policies, CRL distribution points, authority and subject information access, CRL numbers and reasons and the Netscape certificate type. Any other parsed extension reaches the guest with a NULL `parsedValue` and a warning; its `BERvalue` is always there.

Apple TP policy values (`CSSM_TP_POLICYINFO`, `SecPolicySetValue`, `SecPolicySearchCreate`) are typed by the policy OID: SSL, EAP and IPsec options, S/MIME and iChat options, and CRL options. `CSSM_DeriveKey`'s parameter is typed by the context's algorithm: `CSSM_PKCS5_PBKDF2_PARAMS` and `…PBKDF1_PARAMS` (both hold a passphrase pointer); others pass as bytes.

The verify result's evidence is typed by form: the Apple header, the certificate group, and the per-certificate `CSSM_TP_APPLE_EVIDENCE_INFO` array, whose count is the preceding group's.

### Callbacks

- A guest callback in a structure (`CSSM_CRYPTO_DATA`'s, an access credential's challenge callback, an ACL entry's subject callback) becomes a host entry point whose context is a record of the guest function and context, kept for the run (contexts copy credentials and keep calling them). Converted back, the record gives the guest its own function and context, so `CSSM_GetContext` returns what the guest put in.
- A host function pointer in a result (Security's own credentials) reaches the guest as an opaque handle, and becomes the host function again when the guest passes the structure back.
- The challenge and subject callbacks get their request as guest structures and runtime memory functions; the response is converted with the host's `CSSM_MEMORY_FUNCS`.
- `CSSM_ModuleLoad`'s event handler gets a record per handler and context, so `CSSM_ModuleUnload` matches.
- `CSSM_TP_CALLERAUTH_CONTEXT`'s `CallbackWithVerifiedCert` has no context to carry a record; it reaches the host as NULL.
- `MDS_Initialize` returns a table of host functions. The guest gets bridge stubs that run the same conversions over the host table.

### Generated entries replaced

The generator's older rules passed `CSSM_HANDLE` as a 32-bit `long`, which truncates host handles (and could not have matched the guest handles the bridges now return). These generated entries are replaced by the CSSM signature table: `CSSM_CL_CertAbortCache`, `CSSM_CL_CertAbortQuery`, `CSSM_CL_CrlAbortCache`, `CSSM_CL_CrlAbortQuery`, `CSSM_CSP_CreateDigestContext`, `CSSM_CSP_GetOperationalStatistics`, `CSSM_CSP_Logout`, `CSSM_GetModuleGUIDFromHandle`, `CSSM_GetSubserviceUIDFromHandle`, `CSSM_ModuleDetach`, `CSSM_TP_CertReclaimAbort`, `MDS_Terminate`, and `MDS_Install`/`MDS_Uninstall` (now documented failures). The other generated CSSM entries take only `CSSM_CC_HANDLE`s, privileges or identical structures and stay generated.

Two generated Security entries called the wrong host function: the host header binds the macOS `SecCertificateCopyPublicKey` and `SecCertificateCopySerialNumber` to `…$LEGACYMAC` symbols, and the plain names are the iOS variants (`SecCertificateCopyPublicKey(cert, &key)` returned a key pointer as its status). They are hand-written now.

### Data symbols

Unknown data imports resolve to a function stub, so before these bridges a guest passing `&gGuidAppleCSP` or `&CSSMOID_X509V1SubjectNameCStruct` passed stub bytes, and every module attach failed with `CSSMERR_CSSM_MDS_ERROR`. `security_data.h` lists the i386 stub library's data exports the host still exports: 417 `CSSMOID_…` (guest `CSSM_OID` and bytes, 24 bytes), 10 `gGuid…` (16 bytes) and 178 `kSec…` CF strings (guest CF handles, immortal). `kSecCodeDirectoryFlagTable` is a table, `kSecUseKeychainList` is gone from the host, and the 156 `kSecAsn1…` templates (structures of pointers and functions) are not bridged.

## Documented failures

| Function | Result | Reason |
|---|---|---|
| `AuthorizationExecuteWithPrivileges`, headless | `errAuthorizationDenied` | needs an administrator password; the communications pipe is left unchanged |
| `AuthorizationRightSet`, `AuthorizationRightRemove` | `errAuthorizationDenied` | change the system rights database |
| `AuthorizationCreate`, `AuthorizationCopyRights` that would prompt, headless | `errAuthorizationDenied` | would ask for an administrator password |
| `SecTrustSettingsSetTrustSettings`, `…RemoveTrustSettings`, `…ImportExternalRepresentation` | `errAuthorizationDenied` | change trust settings and prompt for authorization |
| `SecTrustSetUserTrust` | `errAuthorizationDenied` | changes the user's trust settings (implemented over trust settings, which prompt) |
| `SecIdentitySetSystemIdentity` | `errAuthorizationDenied` | sets a system-wide identity, which needs administrator authorization |
| `SecKeychainSetDomainDefault`, `SecKeychainSetDomainSearchList` outside the user domain | `errSecWrPerm` | machine-wide keychain preferences |
| `SecKeychainCreate` with `promptUser`, `SecKeychainUnlock` without a password, secure-passphrase `SecKeychainItemExport`/`Import`, when interaction is off or headless | `errSecInteractionNotAllowed` | they show SecurityAgent even with interaction off |
| `MDS_Install`, `MDS_Uninstall` | `CSSMERR_DL_OS_ACCESS_DENIED` | write the system MDS database |

## Conflicts between headers, documentation and the host

- `SSLGetPeerCertificates` answers `unimpErr` on the host; the bridge follows the 10.6 header.
- The host's `SSLAddDistinguishedName` makes a later release of its context abort (natively too).
- `SecPolicyGetValue` answers the SSL host name itself on the host, not the `CSSM_APPLE_TP_SSL_OPTIONS` the 10.6 documentation describes; the bridge passes the bytes it gets.
- `SecPolicyGetTPHandle`, `SecTrustGetTPHandle`, `SecTrustGetCssmResult`, `SecTrustGetCSSMAnchorCertificates` and `SecTrustGetUserTrust` answer `errSecServiceNotAvailable` on the host; they are forwarded and convert their results should a host answer.
- `SecCertificateGetAlgorithmID` answers the public key's algorithm (`rsaEncryption`), not the signature algorithm.
- The Apple CSP refuses PBKDF2 salts shorter than 8 bytes (`CSSMERR_CSP_INVALID_ATTR_SALT`), so RFC 6070's first vectors cannot run; the test uses its long-salt vector.
- `CSSM_DL_GetDbNameFromHandle` is not implemented by the file DL; `CSSM_ModuleLoad` calls no event handler.
- `CSSM_ATTRIBUTE_CSP_HANDLE` is a `uint32` attribute holding a handle, which cannot carry a 64-bit host handle; it is copied as a 32-bit value.

## Not converted

- `CSSM_ModuleAttach`'s `FunctionTable`: the host gets none and the guest's addresses are cleared to NULL (they would be service provider entry points).
- Opaque pointers whose layout depends on a format or request type: `CSSM_PARSED_CERT`/`…CRL` contents, `CSSM_TP_REQUEST_SET`/`RESULT_SET` requests and results, `CSSM_TP_POLICYINFO`'s `PolicyControl`, pass-through parameters, `CSSM_X509EXT_PAIR`'s parsed value, and `CSSM_KR_PROFILE` attributes. They pass as guest memory one way and as opaque handles the other.
- The `kSecAsn1…` templates.

## Tests

`tests/guest/security_*.c` run against the same programs built natively (`-DS32_NATIVE` replaces the documented failures and the calls that would prompt by their documented results):

- `security_auth_tool` — tools started by `AuthorizationExecuteWithPrivileges` with `S32_ADMIN=plain`: arguments, pipe, exit status, for a macOS tool and an i386 one.
- `security_auth` — item sets in and out, external forms, the prompting rule, the documented failures, `AuthorizationFreeItemSet`'s rules.
- `security_keychain` — a keychain under `$TMPDIR` (search list checked before and after, deleted at the end): generic and internet passwords, content and attribute copies and frees, attribute info, modification, creation from content, search, lock and unlock, export and import parameters, callbacks, the domain and prompting failures.
- `security_ssl` — a client handshake over in-process I/O callbacks (the ClientHello goes out through the write callback, a fixed alert comes back through the read callback), connections, cipher arrays, peer ID and DH blobs, `SSLGetPeerCertificates`.
- `security_cssm` — the guest's memory functions, handles, GUIDs and subservice UIDs, SHA-1, HMAC-SHA1, AES-128 (ECB and CBC), PBKDF2, RSA key pairs and signatures, contexts and context attributes (with callbacks and credentials round-tripping), the CL's fields and typed values (names, times, algorithm identifiers, keys, parsed extensions), cached certificates, TP verification and evidence (including failure), group construction, a file DL database under `$TMPDIR` (create, insert, query, get, modify, delete, unique records), MDS, `cssmAlgToOid`/`cssmOidToAlg`.
- `security_objects` — certificate data, names and algorithm, the CL, CSP and keychain handles Security owns used through CSSM, policy values, trust results, access owners and ACLs, the error message string, the trust-setting and identity failures, a `kSec` constant, keychain and item DL/DB handles and unique records.

Untested: the challenge and ACL subject callbacks (no Apple module calls them), keychain callbacks firing (registration and removal are tested; delivery depends on securityd timing), multi-valued field queries (no valid certificate has one), CRL parsing, AC and most TP request calls (the Apple TP does not implement them), and the window-session paths that would show SecurityAgent.
