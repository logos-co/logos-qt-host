#pragma once
// Codec.hpp: `Logos.View 1.0` QML <-> deterministic CBOR value codec and error mapping [B2-C1].

#include "Surface.hpp"

#include <logos/sdk/cbor.hpp>

#include <QJSEngine>
#include <QJSValue>
#include <QString>

#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lcn::qt_host::view {

namespace cbor = ::logos::sdk::cbor;

struct Refusal {
    std::string where;
    std::string why;
    QString message() const
    {
        return where.empty() ? QString::fromStdString(why) : QString::fromStdString(where + ": " + why);
    }
};

struct EncodeOptions {
    std::set<std::string> hostKeys;
    std::string hostKeysWhy = "is filled by the host";
    std::set<std::string> addedLater;
};

class Codec {
public:
    static ::logos::sdk::Expected<cbor::Value, Refusal> encode(
        schema::At at, const QJSValue& value, const EncodeOptions& options = {});

    static QJSValue decode(QJSEngine& engine, schema::At at, const cbor::Value& value);

    static bool parseUint64(std::string_view text, std::uint64_t& out);
    static bool parseInt64(std::string_view text, std::int64_t& out);
    static bool parseHex(std::string_view text, std::vector<std::uint8_t>& out);
    static std::string toHex(std::span<const std::uint8_t> bytes);
};

namespace errors {

inline constexpr const char* kRuntime = "runtime";
inline constexpr const char* kSchema = "schema";
inline constexpr const char* kDomain = "domain";

QJSValue make(QJSEngine& engine, const QString& kind, const QString& code, const QString& message = {},
    const QJSValue& detail = QJSValue(QJSValue::UndefinedValue));

}  // namespace errors

struct Answer {
    bool ok = false;
    QJSValue value;
    QString code;
};

Answer mapAnswer(QJSEngine& engine, const MethodDesc& method, const FailureArm& failure, const cbor::Value& answer,
    bool shown = false);

}  // namespace lcn::qt_host::view
