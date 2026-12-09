void throwie_nvs_init();
void throwie_nvs_commit();
void throwie_nvs_close();

void write_int_to_nvs(const char *key);
int read_int_from_nvs(const char *key);
void write_string_to_nvs(const char *key, const char *value);
const char *read_string_from_nvs(const char *key);

void delete_from_nvs(const char *key);
void wipe_nvs();
