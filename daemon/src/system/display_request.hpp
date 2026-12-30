#pragma once

#include "utils/json_min.hpp"
#include "web/http_ws_server.hpp"
#include <cstdint>

namespace openstation::picture {

struct DisplayReply {
    uint64_t ticket;
    uint32_t status;
    int32_t permille, width, height;
    uint32_t seconds;
};

extern "C" DisplayReply os_display_request(uint32_t, int32_t, uint64_t) noexcept;
extern "C" void os_display_recover() noexcept;

inline HttpResponse failure(const char* msg, int code) {
    auto out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(false);
    out["error"] = json::Value::make_str(msg);
    return HttpResponse::json(out.dump(-1), code);
}

// No shell strings, addresses, paths or raw pixel rectangles in the HTTP API.
// Only the local TV app can initiate a preview. Browsers cannot confirm it.
template<class Request>
inline HttpResponse handle(const HttpRequest& r, bool android, bool updating, Request request) {
    using json::Value;
    if (!r.from_loopback || !r.origin.empty()) return failure("Откройте настройки изображения на телевизоре.", 403);
    if (!android) return failure("Системная калибровка недоступна.", 501);
    uint32_t op = 0;
    int32_t margin = 0;
    uint64_t ticket = 0;
    if (r.method == "POST") {
        Value body;
        if (r.body.size() > 256 || !json::Parser::parse(r.body, body) || !body.is_obj())
            return failure("Некорректный запрос.", 400);
        const auto* action = body.get("action");
        const auto name = action ? action->as_str() : "";
        if (name == "preview") {
            if (updating) return failure("Дождитесь завершения обновления.", 409);
            op = 1;
            const auto* value = body.get("permille");
            if (!value || !value->is_num() || value->as_double(-1) != value->as_int() || value->as_int() < 0 ||
                value->as_int() > 60 || value->as_int() % 5) return failure("Проверьте размер полей.", 400);
            margin = value->as_int();
        } else if (name == "keep" || name == "cancel") {
            op = name == "keep" ? 2 : 3;
            const auto* key = body.get("ticket");
            if (!key || !key->is_num() || key->as_double() < 1 || key->as_double() >= 4503599627370496.0 ||
                key->as_double() != static_cast<double>(key->as_i64())) return failure("Некорректное подтверждение.", 400);
            ticket = static_cast<uint64_t>(key->as_i64());
        } else return failure("Неизвестная команда калибровки.", 400);
    } else if (r.method != "GET") return failure("Недоступный метод.", 405);

    const DisplayReply result = request(op, margin, ticket);
    switch (result.status) {
        case 0: break;
        case 1: return failure("Android не поддерживает настройку полей.", 501);
        case 2: return failure("Проверьте размер полей.", 400);
        case 3: return failure("Завершите предыдущую проверку экрана.", 409);
        case 4: return failure("Время подтверждения истекло.", 409);
        case 5: return failure("Параметры экрана изменились. Откройте настройку заново.", 409);
        case 7: return failure("Возвращаем прежние границы. Подождите несколько секунд.", 503);
        default: return failure("Не удалось применить границы экрана.", 500);
    }
    auto out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["permille"] = Value::make_int(result.permille);
    out["width"] = Value::make_int(result.width);
    out["height"] = Value::make_int(result.height);
    out["seconds"] = Value::make_int(result.seconds);
    out["ticket"] = Value::make_int(static_cast<int64_t>(result.ticket));
    return HttpResponse::json(out.dump(-1));
}
} // namespace openstation::picture
