// Host build of the real page and form validation, driven by serve.py.
// Usage: render setup|normal [message]; saved form bodies (if any) are read from stdin, one per line.
#include <cstdio>
#include <iostream>
#include <string>
#include "form.h"

int main(int argc, char **argv) {
  const bool normal = argc > 1 && std::string(argv[1]) == "normal";
  AppConfig config{};
  std::string message = argc > 2 ? argv[2] : "";
  bool has_ca = false;
  int status = 0;
  // One saved form body per line, replayed in order so that "blank keeps saved" works as on the device.
  for (std::string body; std::getline(std::cin, body);) {
    form::Fields fields = text::parse_form(body);
    const form::Result result = form::apply(fields, config);
    status = result.error.empty() ? 0 : 1;
    if (status) {
      message = result.error;
    } else {
      config = result.config;
      if (result.ca_action != form::CaAction::KEEP)
        has_ca = result.ca_action == form::CaAction::REPLACE;
    }
  }
  const char *pairing = "<p><em>Preview: the QR code and pairing code are only generated on the device.</em></p>";
  fputs(form::page(config, {normal, has_ca, message, normal ? pairing : ""}).c_str(), stdout);
  return status;
}
