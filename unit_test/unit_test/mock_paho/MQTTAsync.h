#ifndef MMBK_TEST_MOCK_PAHO_MQTTASYNC_H
#define MMBK_TEST_MOCK_PAHO_MQTTASYNC_H

// Minimal mock of the Eclipse Paho MQTTAsync C API, providing only what
// mmbkpp::paho_mqtt needs to compile. The implementation lives in
// unit_test/unit_test/test_paho_async_client.cpp.

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MQTTASYNC_SUCCESS 0
#define MQTTASYNC_FAILURE -1
#define MQTTASYNC_DISCONNECTED -3
#define MQTTASYNC_BAD_PROTOCOL -14

#define MQTTVERSION_DEFAULT 0
#define MQTTVERSION_3_1 3
#define MQTTVERSION_3_1_1 4
#define MQTTVERSION_5 5

#define MQTT_SSL_VERSION_DEFAULT 0
#define MQTT_SSL_VERSION_TLS_1_0 1
#define MQTT_SSL_VERSION_TLS_1_1 2
#define MQTT_SSL_VERSION_TLS_1_2 3
#define MQTT_SSL_VERSION_TLS_1_3 4

enum MQTTReasonCodes
{
    MQTTREASONCODE_SUCCESS = 0x00,
    MQTTREASONCODE_UNSPECIFIED_ERROR = 0x80,
};

typedef struct MQTTProperties
{
    int count;
} MQTTProperties;

#define MQTTProperties_initializer { 0 }

typedef void* MQTTAsync;
typedef int MQTTAsync_token;

typedef struct MQTTAsync_message
{
    char struct_id[4];
    int struct_version;
    int payloadlen;
    void* payload;
    int qos;
    int retained;
    int dup;
    int msgid;
    MQTTProperties properties;
} MQTTAsync_message;

#define MQTTAsync_message_initializer { {'M', 'Q', 'T', 'M'}, 1, 0, NULL, 0, 0, 0, 0, MQTTProperties_initializer }

typedef struct MQTTAsync_successData
{
    MQTTAsync_token token;
} MQTTAsync_successData;

typedef struct MQTTAsync_successData5
{
    MQTTAsync_token token;
    enum MQTTReasonCodes reasonCode;
    MQTTProperties properties;
} MQTTAsync_successData5;

typedef struct MQTTAsync_failureData
{
    MQTTAsync_token token;
    int code;
    const char* message;
} MQTTAsync_failureData;

typedef struct MQTTAsync_failureData5
{
    MQTTAsync_token token;
    enum MQTTReasonCodes reasonCode;
    MQTTProperties properties;
    int code;
    const char* message;
    int packet_type;
} MQTTAsync_failureData5;

typedef void MQTTAsync_onSuccess(void* context, MQTTAsync_successData* response);
typedef void MQTTAsync_onSuccess5(void* context, MQTTAsync_successData5* response);
typedef void MQTTAsync_onFailure(void* context, MQTTAsync_failureData* response);
typedef void MQTTAsync_onFailure5(void* context, MQTTAsync_failureData5* response);

typedef struct MQTTAsync_connectData
{
    char struct_id[4];
    int struct_version;
    int MQTTVersion;
} MQTTAsync_connectData;

typedef int MQTTAsync_messageArrived(void* context, char* topicName, int topicLen, MQTTAsync_message* message);
typedef void MQTTAsync_deliveryComplete(void* context, MQTTAsync_token token);
typedef void MQTTAsync_connectionLost(void* context, char* cause);
typedef void MQTTAsync_connected(void* context, char* cause);
typedef void MQTTAsync_disconnected(void* context, MQTTProperties* properties, enum MQTTReasonCodes reasonCode);

typedef struct MQTTAsync_SSLOptions
{
    char struct_id[4];
    int struct_version;
    const char* trustStore;
    const char* keyStore;
    const char* privateKey;
    const char* privateKeyPassword;
    const char* enabledCipherSuites;
    int enableServerCertAuth;
    int sslVersion;
    int verify;
    const char* CApath;
    int (*ssl_error_cb)(const char* str, size_t len, void* u);
    void* ssl_error_context;
    unsigned int (*ssl_psk_cb)(const char* hint, char* identity, unsigned int max_identity_len, unsigned char* psk, unsigned int max_psk_len, void* u);
    void* ssl_psk_context;
    int disableDefaultTrustStore;
} MQTTAsync_SSLOptions;

#define MQTTAsync_SSLOptions_initializer { {'M', 'Q', 'T', 'S'}, 5, NULL, NULL, NULL, NULL, NULL, 1, MQTT_SSL_VERSION_DEFAULT, 0, NULL, NULL, NULL, NULL, NULL, 0 }

typedef struct MQTTAsync_createOptions
{
    char struct_id[4];
    int struct_version;
    int sendWhileDisconnected;
    int maxBufferedMessages;
    int MQTTVersion;
} MQTTAsync_createOptions;

#define MQTTAsync_createOptions_initializer  { {'M', 'Q', 'C', 'O'}, 2, 0, 100, MQTTVERSION_DEFAULT }
#define MQTTAsync_createOptions_initializer5 { {'M', 'Q', 'C', 'O'}, 2, 0, 100, MQTTVERSION_5 }

typedef struct MQTTAsync_connectOptions
{
    char struct_id[4];
    int struct_version;
    int keepAliveInterval;
    int cleansession;
    int maxInflight;
    int connectTimeout;
    int retryInterval;
    int MQTTVersion;
    int automaticReconnect;
    int minRetryInterval;
    int maxRetryInterval;
    int cleanstart;
    const char* username;
    const char* password;
    MQTTAsync_SSLOptions* ssl;
    void* context;
    MQTTAsync_onSuccess* onSuccess;
    MQTTAsync_onFailure* onFailure;
    MQTTAsync_onSuccess5* onSuccess5;
    MQTTAsync_onFailure5* onFailure5;
} MQTTAsync_connectOptions;

#define MQTTAsync_connectOptions_initializer  { {'M', 'Q', 'T', 'C'}, 8, 60, 1, 65535, 30, 0, MQTTVERSION_DEFAULT, 0, 1, 60, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL }
#define MQTTAsync_connectOptions_initializer5 { {'M', 'Q', 'T', 'C'}, 8, 60, 0, 65535, 30, 0, MQTTVERSION_5, 0, 1, 60, 1, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL }

typedef struct MQTTAsync_disconnectOptions
{
    char struct_id[4];
    int struct_version;
    int timeout;
    MQTTAsync_onSuccess* onSuccess;
    MQTTAsync_onFailure* onFailure;
    void* context;
    MQTTProperties properties;
    enum MQTTReasonCodes reasonCode;
    MQTTAsync_onSuccess5* onSuccess5;
    MQTTAsync_onFailure5* onFailure5;
} MQTTAsync_disconnectOptions;

#define MQTTAsync_disconnectOptions_initializer  { {'M', 'Q', 'T', 'D'}, 0, 0, NULL, NULL, NULL, MQTTProperties_initializer, MQTTREASONCODE_SUCCESS, NULL, NULL }
#define MQTTAsync_disconnectOptions_initializer5 { {'M', 'Q', 'T', 'D'}, 1, 0, NULL, NULL, NULL, MQTTProperties_initializer, MQTTREASONCODE_SUCCESS, NULL, NULL }

typedef struct MQTTAsync_responseOptions
{
    char struct_id[4];
    int struct_version;
    MQTTAsync_onSuccess* onSuccess;
    MQTTAsync_onFailure* onFailure;
    void* context;
    MQTTAsync_token token;
    MQTTAsync_onSuccess5* onSuccess5;
    MQTTAsync_onFailure5* onFailure5;
    MQTTProperties properties;
} MQTTAsync_responseOptions;

#define MQTTAsync_responseOptions_initializer { {'M', 'Q', 'T', 'R'}, 1, NULL, NULL, NULL, 0, NULL, NULL, MQTTProperties_initializer }

int MQTTAsync_createWithOptions(MQTTAsync* handle, const char* serverURI, const char* clientId,
    int persistence_type, void* persistence_context, MQTTAsync_createOptions* options);
int MQTTAsync_setCallbacks(MQTTAsync handle, void* context, MQTTAsync_connectionLost* cl,
    MQTTAsync_messageArrived* ma, MQTTAsync_deliveryComplete* dc);
int MQTTAsync_setConnected(MQTTAsync handle, void* context, MQTTAsync_connected* co);
int MQTTAsync_setDisconnected(MQTTAsync handle, void* context, MQTTAsync_disconnected* co);
int MQTTAsync_connect(MQTTAsync handle, const MQTTAsync_connectOptions* options);
int MQTTAsync_disconnect(MQTTAsync handle, const MQTTAsync_disconnectOptions* options);
int MQTTAsync_isConnected(MQTTAsync handle);
int MQTTAsync_sendMessage(MQTTAsync handle, const char* destinationName, const MQTTAsync_message* msg,
    MQTTAsync_responseOptions* response);
int MQTTAsync_subscribe(MQTTAsync handle, const char* topic, int qos, MQTTAsync_responseOptions* response);
int MQTTAsync_unsubscribe(MQTTAsync handle, const char* topic, MQTTAsync_responseOptions* response);
void MQTTAsync_destroy(MQTTAsync* handle);
void MQTTAsync_free(void* ptr);
void MQTTAsync_freeMessage(MQTTAsync_message** msg);

#ifdef __cplusplus
}
#endif

#endif // MMBK_TEST_MOCK_PAHO_MQTTASYNC_H
