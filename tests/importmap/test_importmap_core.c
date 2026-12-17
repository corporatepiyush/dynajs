#include "core/dyn-importmap.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_basic_and_scopes(void)
{
    const char* json =
        "{"
        "  \"imports\": {"
        "    \"lodash\": \"./vendor/lodash/index.js\","
        "    \"pkg/\": \"./vendor/pkg/\","
        "    \"pkg/sub/\": \"./vendor/sub/\","
        "    \"blocked\": null"
        "  },"
        "  \"scopes\": {"
        "    \"./app/\": { \"lodash\": \"./app/lodash2.js\" },"
        "    \"./app/deep/\": { \"lodash\": \"./app/deep/lodash3.js\" }"
        "  }"
        "}";
    char err[256] = { 0 };
    dyn_importmap_t* m = dyn_importmap_parse(json, strlen(json), "/proj/", err, sizeof(err));
    assert(m != NULL);

    char* out = NULL;
    assert(dyn_importmap_resolve(m, "/proj/main.js", "lodash", &out, err, sizeof(err)) == IMAP_OK);
    assert(strcmp(out, "/proj/vendor/lodash/index.js") == 0);
    free(out);

    assert(dyn_importmap_resolve(m, "/proj/main.js", "pkg/a.js", &out, err, sizeof(err)) == IMAP_OK);
    assert(strcmp(out, "/proj/vendor/pkg/a.js") == 0);
    free(out);

    assert(dyn_importmap_resolve(m, "/proj/main.js", "pkg/sub/b.js", &out, err, sizeof(err)) == IMAP_OK);
    assert(strcmp(out, "/proj/vendor/sub/b.js") == 0);
    free(out);

    assert(dyn_importmap_resolve(m, "/proj/app/x.js", "lodash", &out, err, sizeof(err)) == IMAP_OK);
    assert(strcmp(out, "/proj/app/lodash2.js") == 0);
    free(out);

    assert(dyn_importmap_resolve(m, "/proj/app/deep/y.js", "lodash", &out, err, sizeof(err)) == IMAP_OK);
    assert(strcmp(out, "/proj/app/deep/lodash3.js") == 0);
    free(out);

    assert(dyn_importmap_resolve(m, "/proj/main.js", "dyna:hash", &out, err, sizeof(err)) == IMAP_OK);
    assert(strcmp(out, "dyna:hash") == 0);
    free(out);

    assert(dyn_importmap_resolve(m, "/proj/main.js", "blocked", &out, err, sizeof(err)) == IMAP_ERR_BLOCKED);
    assert(dyn_importmap_resolve(m, "/proj/main.js", "pkg/../secret.js", &out, err, sizeof(err)) == IMAP_ERR_BACKTRACK);
    assert(dyn_importmap_resolve(m, "/proj/main.js", "unmapped", &out, err, sizeof(err)) == IMAP_ERR_UNMAPPED);

    dyn_importmap_free(m);
}

int main(void)
{
    test_basic_and_scopes();
    printf("test_importmap_core: OK\n");
    return 0;
}
