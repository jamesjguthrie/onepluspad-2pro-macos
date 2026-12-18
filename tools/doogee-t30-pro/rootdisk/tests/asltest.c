// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sends one message to syslogd through Apple's ASL library and looks for it in syslogd's database.
// Programs built with an SDK after 10.11 send ASL messages to logd instead, so build it like this:
//   clang -arch arm64 -mmacosx-version-min=11.0 -o a asltest.c; vtool -set-build-version macos 11.0 10.11 -replace -output asltest a; codesign -f -s - asltest
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <asl.h>
#include <stdio.h>
#include <syslog.h>
#include <unistd.h>
int main(int n, char **v) {
    const char *text = n > 1 ? v[1] : "t30 asl message";
    aslclient c = asl_open("t30test", "user", ASL_OPT_NO_DELAY | ASL_OPT_NO_REMOTE);
    printf("asl_open %s\n", c ? "ok" : "failed");
    printf("asl_log %d\n", asl_log(c, NULL, ASL_LEVEL_NOTICE, "%s", text));
    openlog("t30sys", LOG_PID, LOG_USER); syslog(LOG_NOTICE, "%s via syslog(3)", text);
    int found = 0, t = 0;      // syslogd can be slow while a system starts: wait up to a minute for both messages, and say how long it took
    for (; found < 2 && t < 60; t++) {
        sleep(1); found = 0;
        aslmsg q = asl_new(ASL_TYPE_QUERY); asl_set_query(q, ASL_KEY_MSG, text, ASL_QUERY_OP_EQUAL | ASL_QUERY_OP_SUBSTRING);
        aslresponse r = asl_search(c, q); aslmsg m;
        while ((m = asl_next(r))) { found++; printf("database: %s: %s\n", asl_get(m, ASL_KEY_SENDER), asl_get(m, ASL_KEY_MSG)); }
        asl_free(q); aslresponse_free(r);
    }
    printf("found in database: %d after %d s\n", found, t); return found >= 2 ? 0 : 1;
}
