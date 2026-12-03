// Host build of the real page and form validation, driven by serve.py.
// Usage: render setup|normal [message]; the saved form body (if any) is read from stdin.
#include <cstdio>
#include <iostream>
#include <iterator>
#include <string>
#include "form.h"

int main(int argc, char **argv) {
  const bool normal = argc > 1 && std::string(argv[1]) == "normal";
  const std::string body((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
  AppConfig config{};
  std::string message = argc > 2 ? argv[2] : "";
  bool has_ca = false;
  int status = 0;
  if (!body.empty()) {
    form::Fields fields = text::parse_form(body);
    const form::Result result = form::apply(fields, config);
    if (result.error.empty()) {
      config = result.config;
      has_ca = result.ca_action == form::CaAction::REPLACE;
    } else {
      message = result.error;
      status = 1;
    }
  }
  const char *pairing = "<p><em>Preview: the QR code and pairing code are only generated on the device.</em></p>";
  fputs(form::page(config, {normal, has_ca, message, normal ? pairing : ""}).c_str(), stdout);
  return status;
}
