// target: 10.10
// The one set of functions for messages, queries and lists that the message log has had since Mac OS X 10.10.
#include <asl.h>
#include <stdint.h>
#include <stdio.h>

static const char *text(asl_object_t o) { return o ? asl_get(o, ASL_KEY_MSG) : "-"; }

int main(void)
{
    asl_object_t list = asl_new(ASL_TYPE_LIST), query = asl_new(ASL_TYPE_QUERY), messages[3];
    printf("types %u %u count %d\n", asl_get_type(list), asl_get_type(query), (int)asl_count(list));
    for (int k = 0; k < 3; ++k) {
        char name[2] = {'a' + k, 0};
        messages[k] = asl_new(ASL_TYPE_MSG);
        asl_set(messages[k], ASL_KEY_MSG, name);
        asl_set(messages[k], "Number", "1");
    }
    printf("message %u of %d\n", asl_get_type(messages[0]), (int)asl_count(messages[0]));
    asl_append(list, messages[0]);
    asl_append(list, messages[1]);
    asl_prepend(list, messages[2]);
    printf("%d:", (int)asl_count(list));
    for (int k = 0; k < 4; ++k) printf(" %s", text(asl_get_index(list, k)));
    printf("\nforward:");
    for (int k = 0; k < 5; ++k) printf(" %s", text(asl_next(list)));
    printf("\nbackward:");
    for (int k = 0; k < 5; ++k) printf(" %s", text(asl_prev(list)));
    asl_reset_iteration(list, 0);
    printf("\nboth: %s", text(asl_next(list)));
    printf(" %s", text(asl_next(list)));
    printf(" %s", text(asl_prev(list)));
    printf(" %s\n", text(asl_next(list)));
    asl_reset_iteration(list, 1);
    printf("from the second %s", text(asl_next(list)));
    asl_reset_iteration(list, SIZE_MAX);
    printf(", from the end %s\n", text(asl_prev(list)));
    asl_release(messages[0]);
    printf("kept by the list: %s\n", text(asl_get_index(list, 1)));
    asl_retain(messages[2]);
    asl_release(messages[2]);
    printf("retained: %s\n", text(messages[2]));
    asl_release(messages[1]);
    asl_release(messages[2]);
    printf("nothing: %d %u %d\n", (int)asl_count(NULL), asl_get_type(NULL), asl_next(NULL) == NULL);
    printf("message %d\n", asl_log_message(ASL_LEVEL_DEBUG, "%s %d", "number", 1));
    asl_release(query);
    asl_release(list);
    return 0;
}
