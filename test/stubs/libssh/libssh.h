// Stand-in for libssh's libssh/libssh.h on the PC tests (see test/stubs/stubs.h):
// the names main/ssh.c uses, so that it builds without libssh. The numbers are
// this file's own, not libssh's: nothing here talks to a real libssh. A test
// that links ssh.c with this fakes the functions, and with them a server
// (test/seams_test.c). test/ssh.sh tests ssh.c against the real libssh.
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef int socket_t;
typedef struct ssh_session_struct *ssh_session;
typedef struct ssh_channel_struct *ssh_channel;
typedef struct ssh_key_struct *ssh_key;
typedef struct ssh_message_struct *ssh_message;

#define SSH_OK    0
#define SSH_ERROR (-1)
#define SSH_AGAIN (-2)
#define SSH_EOF   (-127)

#define SSH_NO_ERROR 0
#define SSH_FATAL    2 // ssh_get_error_code(): the session is broken

enum ssh_auth_e {
    SSH_AUTH_ERROR = -1,
    SSH_AUTH_SUCCESS = 0,
    SSH_AUTH_DENIED,
    SSH_AUTH_PARTIAL,
    SSH_AUTH_INFO,
    SSH_AUTH_AGAIN,
};
#define SSH_AUTH_METHOD_PASSWORD    0x02
#define SSH_AUTH_METHOD_PUBLICKEY   0x04
#define SSH_AUTH_METHOD_INTERACTIVE 0x10

enum ssh_keytypes_e {
    SSH_KEYTYPE_UNKNOWN,
    SSH_KEYTYPE_RSA,
    SSH_KEYTYPE_ED25519,
    SSH_KEYTYPE_ECDSA_P256,
    SSH_KEYTYPE_ECDSA_P384,
    SSH_KEYTYPE_ECDSA_P521,
};
enum ssh_publickey_hash_type {
    SSH_PUBLICKEY_HASH_SHA1,
    SSH_PUBLICKEY_HASH_MD5,
    SSH_PUBLICKEY_HASH_SHA256
};
enum ssh_options_e {
    SSH_OPTIONS_HOST,
    SSH_OPTIONS_PORT,
    SSH_OPTIONS_USER,
    SSH_OPTIONS_TIMEOUT,
    SSH_OPTIONS_FD,
    SSH_OPTIONS_KEY_EXCHANGE,
    SSH_OPTIONS_HOSTKEYS,
    SSH_OPTIONS_CIPHERS_C_S,
    SSH_OPTIONS_CIPHERS_S_C,
    SSH_OPTIONS_HMAC_C_S,
    SSH_OPTIONS_HMAC_S_C,
    SSH_OPTIONS_PROCESS_CONFIG,
};

int ssh_init(void);
ssh_session ssh_new(void);
void ssh_free(ssh_session session); // also closes the socket given with SSH_OPTIONS_FD
int ssh_options_set(ssh_session session, enum ssh_options_e type, const void *value);
int ssh_connect(ssh_session session);
void ssh_disconnect(ssh_session session);
const char *ssh_get_error(void *error);
int ssh_get_error_code(void *error);
const char *ssh_get_serverbanner(ssh_session session);
int ssh_is_connected(ssh_session session);
void ssh_set_blocking(ssh_session session, int blocking);

int ssh_get_server_publickey(ssh_session session, ssh_key *key);
int ssh_get_publickey_hash(const ssh_key key, enum ssh_publickey_hash_type type,
                           unsigned char **hash, size_t *len);
char *ssh_get_fingerprint_hash(enum ssh_publickey_hash_type type, unsigned char *hash, size_t len);
void ssh_clean_pubkey_hash(unsigned char **hash);
void ssh_string_free_char(char *s);
enum ssh_keytypes_e ssh_key_type(const ssh_key key);
const char *ssh_key_type_to_char(enum ssh_keytypes_e type);
enum ssh_keytypes_e ssh_key_type_from_name(const char *name);
void ssh_key_free(ssh_key key);
int ssh_pki_import_privkey_base64(const char *b64, const char *passphrase, void *auth_fn,
                                  void *auth_data, ssh_key *key);
int ssh_pki_export_privkey_base64(const ssh_key key, const char *passphrase, void *auth_fn,
                                  void *auth_data, char **b64);
int ssh_pki_export_pubkey_base64(const ssh_key key, char **b64);
int ssh_pki_import_pubkey_base64(const char *b64, enum ssh_keytypes_e type, ssh_key *key);
int ssh_pki_generate(enum ssh_keytypes_e type, int bits, ssh_key *key);

int ssh_userauth_none(ssh_session session, const char *user);
int ssh_userauth_list(ssh_session session, const char *user);
int ssh_userauth_try_publickey(ssh_session session, const char *user, const ssh_key key);
int ssh_userauth_publickey(ssh_session session, const char *user, const ssh_key key);
int ssh_userauth_password(ssh_session session, const char *user, const char *password);
int ssh_userauth_kbdint(ssh_session session, const char *user, const char *submethods);
int ssh_userauth_kbdint_getnprompts(ssh_session session);
const char *ssh_userauth_kbdint_getprompt(ssh_session session, unsigned i, char *echo);
int ssh_userauth_kbdint_setanswer(ssh_session session, unsigned i, const char *answer);

ssh_channel ssh_channel_new(ssh_session session);
int ssh_channel_open_session(ssh_channel channel);
int ssh_channel_request_env(ssh_channel channel, const char *name, const char *value);
int ssh_channel_request_pty_size_modes(ssh_channel channel, const char *term, int cols, int rows,
                                       const unsigned char *modes, size_t modes_len);
int ssh_channel_request_shell(ssh_channel channel);
int ssh_channel_request_exec(ssh_channel channel, const char *cmd);
int ssh_channel_change_pty_size(ssh_channel channel, int cols, int rows);
int ssh_channel_read_nonblocking(ssh_channel channel, void *dest, uint32_t count, int is_stderr);
int ssh_channel_read_timeout(ssh_channel channel, void *dest, uint32_t count, int is_stderr,
                             int timeout_ms);
int ssh_channel_write(ssh_channel channel, const void *data, uint32_t len);
uint32_t ssh_channel_window_size(ssh_channel channel);
int ssh_channel_is_closed(ssh_channel channel);
int ssh_channel_is_eof(ssh_channel channel);
int ssh_channel_get_exit_state(ssh_channel channel, uint32_t *exit_code, char **exit_signal,
                               int *core_dumped);
int ssh_channel_close(ssh_channel channel);
void ssh_channel_free(ssh_channel channel);
