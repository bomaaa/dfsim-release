#include "dot_attr_helpers.h"

#include "errors.h"

int parse_int_attr(const AttrList& attrs, const std::string& key, const std::string& node_name,
                    int min_val, int default_val) {
  const std::string* v = attrs.find(key);
  if (!v) return default_val;
  try {
    size_t idx = 0;
    int val = std::stoi(*v, &idx);
    if (idx != v->size()) throw std::invalid_argument("trailing characters");
    if (val < min_val) throw std::invalid_argument("below minimum");
    return val;
  } catch (const std::exception&) {
    throw LoadError("node '" + node_name + "': attribute '" + key + "'='" + *v +
                     "' must be an integer >= " + std::to_string(min_val));
  }
}
