// For pam.sh. pam_ask SERVICE USER TEXT: "yes" when SERVICE takes TEXT as USER's password, else "no".
#include <security/pam_appl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int answer(int n, const struct pam_message **m, struct pam_response **r, void *text) {
    *r = calloc(n, sizeof **r);
    for (int i = 0; i < n; i++)
        if (m[i]->msg_style == PAM_PROMPT_ECHO_OFF || m[i]->msg_style == PAM_PROMPT_ECHO_ON) (*r)[i].resp = strdup(text);
    return PAM_SUCCESS;
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    struct pam_conv conv = {answer, argv[3]};
    pam_handle_t *h;
    if (pam_start(argv[1], argv[2], &conv, &h) != PAM_SUCCESS) return puts("no service"), 1;
    pam_set_item(h, PAM_RHOST, "stillwater-password-only");
    int rc = pam_authenticate(h, 0);
    if (rc == PAM_SUCCESS) rc = pam_acct_mgmt(h, 0);
    pam_end(h, rc);
    puts(rc == PAM_SUCCESS ? "yes" : "no");
    return rc != PAM_SUCCESS;
}
