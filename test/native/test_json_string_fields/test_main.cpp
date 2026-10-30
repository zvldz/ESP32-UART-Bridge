// Native tests: the ArduinoJson behavior /save relies on for string fields
// (parity, device4_target_ip). A non-string value converts to a null
// const char*, so those fields are processed only when is<const char*>()
// holds (audit finding S5-013).
#include <unity.h>
#include <ArduinoJson.h>

void setUp() {}
void tearDown() {}

static JsonDocument parse(const char* json) {
    JsonDocument doc;
    TEST_ASSERT_FALSE(deserializeJson(doc, json));
    return doc;
}

void test_non_string_converts_to_null_S5_013() {
    const char* cases[] = {"{\"parity\":1}", "{\"parity\":null}", "{\"parity\":[]}", "{\"parity\":{}}", "{\"parity\":true}"};
    for (const char* json : cases) {
        JsonDocument doc = parse(json);
        TEST_ASSERT_TRUE_MESSAGE(doc.containsKey("parity"), json);   // The old guard passes...
        const char* s = doc["parity"];
        TEST_ASSERT_NULL_MESSAGE(s, json);                            // ...and yields NULL
        TEST_ASSERT_FALSE_MESSAGE(doc["parity"].is<const char*>(), json);  // The new guard rejects
    }
}

void test_string_accepted() {
    JsonDocument doc = parse("{\"parity\":\"even\",\"device4_target_ip\":\"\"}");
    TEST_ASSERT_TRUE(doc["parity"].is<const char*>());
    TEST_ASSERT_EQUAL_STRING("even", (const char*)doc["parity"]);
    TEST_ASSERT_TRUE(doc["device4_target_ip"].is<const char*>());     // Empty string is a string
}

void test_missing_field_skipped() {
    JsonDocument doc = parse("{}");
    TEST_ASSERT_FALSE(doc["parity"].is<const char*>());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_non_string_converts_to_null_S5_013);
    RUN_TEST(test_string_accepted);
    RUN_TEST(test_missing_field_skipped);
    return UNITY_END();
}
