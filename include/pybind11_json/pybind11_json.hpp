/***************************************************************************
* Copyright (c) 2019, Martin Renou                                         *
*                                                                          *
* Distributed under the terms of the BSD 3-Clause License.                 *
*                                                                          *
* The full license is in the file LICENSE, distributed with this software. *
****************************************************************************/

#ifndef PYBIND11_JSON_HPP
#define PYBIND11_JSON_HPP

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

#include "pybind11/pybind11.h"

namespace py = pybind11;
namespace nl = nlohmann;

namespace pyjson
{
    namespace detail
    {
        inline py::object new_str(const std::string& s)
        {
            PyObject* res = PyUnicode_FromStringAndSize(s.data(), static_cast<Py_ssize_t>(s.size()));
            if (res == nullptr)
            {
                throw py::error_already_set();
            }
            return py::reinterpret_steal<py::object>(res);
        }

        // Read a Python str as UTF-8 without the intermediate copies of py::cast<std::string>
        inline std::string utf8(PyObject* obj)
        {
            Py_ssize_t size = 0;
            const char* data = PyUnicode_AsUTF8AndSize(obj, &size);
            if (data == nullptr)
            {
                throw py::error_already_set();
            }
            return std::string(data, static_cast<std::size_t>(size));
        }

        inline std::string base64_encode(const char* data, std::size_t size)
        {
            static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out(((size + 2) / 3) * 4, '=');
            const unsigned char* in = reinterpret_cast<const unsigned char*>(data);
            char* o = &out[0];
            std::size_t i = 0;
            for (; i + 2 < size; i += 3, o += 4)
            {
                const std::uint32_t n = std::uint32_t(in[i]) << 16 | std::uint32_t(in[i + 1]) << 8 | in[i + 2];
                o[0] = table[(n >> 18) & 63];
                o[1] = table[(n >> 12) & 63];
                o[2] = table[(n >> 6) & 63];
                o[3] = table[n & 63];
            }
            if (i < size)
            {
                // One or two remaining bytes, the end of the output is already '=' padding
                const bool two = i + 1 < size;
                const std::uint32_t n = std::uint32_t(in[i]) << 16 | (two ? std::uint32_t(in[i + 1]) << 8 : 0u);
                o[0] = table[(n >> 18) & 63];
                o[1] = table[(n >> 12) & 63];
                if (two)
                {
                    o[2] = table[(n >> 6) & 63];
                }
            }
            return out;
        }

        // RAII guard pushing a container on the stack of containers being converted,
        // used to detect circular references. The stack only holds the ancestors of
        // the current object, so it stays as small as the nesting depth.
        class ref_guard
        {
        public:

            ref_guard(std::vector<const PyObject*>& refs, const PyObject* obj)
                : m_refs(refs)
            {
                if (std::find(m_refs.begin(), m_refs.end(), obj) != m_refs.end())
                {
                    throw std::runtime_error("Circular reference detected");
                }
                m_refs.push_back(obj);
            }

            ~ref_guard()
            {
                m_refs.pop_back();
            }

            ref_guard(const ref_guard&) = delete;
            ref_guard& operator=(const ref_guard&) = delete;

        private:

            std::vector<const PyObject*>& m_refs;
        };

        inline nl::json to_json_impl(PyObject* obj, std::vector<const PyObject*>& refs);

        inline nl::json to_json_item(PyObject* item, std::vector<const PyObject*>& refs)
        {
            // Own a reference while converting: converting a non-str dict key calls
            // arbitrary Python code, which could drop the last reference to the item.
            py::object guard = py::reinterpret_borrow<py::object>(item);
            return to_json_impl(item, refs);
        }

        inline nl::json to_json_impl(PyObject* obj, std::vector<const PyObject*>& refs)
        {
            if (obj == nullptr || obj == Py_None)
            {
                return nullptr;
            }
            if (PyBool_Check(obj))
            {
                return obj == Py_True;
            }
            if (PyLong_Check(obj))
            {
                static_assert(sizeof(long long) == sizeof(nl::json::number_integer_t), "unexpected integer size");
                static_assert(sizeof(unsigned long long) == sizeof(nl::json::number_unsigned_t), "unexpected integer size");

                int overflow = 0;
                const long long s = PyLong_AsLongLongAndOverflow(obj, &overflow);
                if (overflow == 0)
                {
                    if (s == -1 && PyErr_Occurred())
                    {
                        throw py::error_already_set();
                    }
                    return static_cast<nl::json::number_integer_t>(s);
                }
                if (overflow > 0)
                {
                    const unsigned long long u = PyLong_AsUnsignedLongLong(obj);
                    if (!(u == static_cast<unsigned long long>(-1) && PyErr_Occurred()))
                    {
                        return static_cast<nl::json::number_unsigned_t>(u);
                    }
                    PyErr_Clear();
                }
                throw std::runtime_error("to_json received an integer out of range for both nl::json::number_integer_t and nl::json::number_unsigned_t type: " + py::repr(obj).cast<std::string>());
            }
            if (PyFloat_Check(obj))
            {
                return PyFloat_AS_DOUBLE(obj);
            }
            if (PyBytes_Check(obj))
            {
                return base64_encode(PyBytes_AS_STRING(obj), static_cast<std::size_t>(PyBytes_GET_SIZE(obj)));
            }
            if (PyUnicode_Check(obj))
            {
                return utf8(obj);
            }
            if (PyList_Check(obj) || PyTuple_Check(obj))
            {
                ref_guard guard(refs, obj);
                const bool is_list = PyList_Check(obj);

                auto out = nl::json::array();
                auto& arr = out.get_ref<nl::json::array_t&>();
                arr.reserve(static_cast<std::size_t>(Py_SIZE(obj)));
                // The size is read at each iteration since a list may be mutated by
                // Python code called during the conversion.
                for (Py_ssize_t i = 0; i < Py_SIZE(obj); ++i)
                {
                    PyObject* item = is_list ? PyList_GET_ITEM(obj, i) : PyTuple_GET_ITEM(obj, i);
                    arr.push_back(to_json_item(item, refs));
                }
                return out;
            }
            if (PyDict_Check(obj))
            {
                ref_guard guard(refs, obj);

                auto out = nl::json::object();
                auto& map = out.get_ref<nl::json::object_t&>();
                Py_ssize_t pos = 0;
                PyObject* key = nullptr;
                PyObject* value = nullptr;
                while (PyDict_Next(obj, &pos, &key, &value))
                {
                    std::string k;
                    if (PyUnicode_Check(key))
                    {
                        k = utf8(key);
                    }
                    else
                    {
                        // str(key) runs arbitrary Python code, own the key and value meanwhile
                        py::object owned_key = py::reinterpret_borrow<py::object>(key);
                        py::object owned_value = py::reinterpret_borrow<py::object>(value);
                        PyObject* str_key = PyObject_Str(key);
                        if (str_key == nullptr)
                        {
                            throw py::error_already_set();
                        }
                        py::object owned_str_key = py::reinterpret_steal<py::object>(str_key);
                        k = utf8(str_key);
                    }
                    map.insert_or_assign(std::move(k), to_json_item(value, refs));
                }
                return out;
            }

            throw std::runtime_error("to_json not implemented for this type of object: " + py::repr(obj).cast<std::string>());
        }
    }

    inline py::object from_json(const nl::json& j)
    {
        switch (j.type())
        {
            case nl::json::value_t::null:
                return py::none();
            case nl::json::value_t::boolean:
                return py::bool_(j.get<bool>());
            case nl::json::value_t::number_unsigned:
                return py::int_(j.get<nl::json::number_unsigned_t>());
            case nl::json::value_t::number_integer:
                return py::int_(j.get<nl::json::number_integer_t>());
            case nl::json::value_t::number_float:
                return py::float_(j.get<double>());
            case nl::json::value_t::string:
                return detail::new_str(j.get_ref<const std::string&>());
            case nl::json::value_t::array:
            {
                const auto& arr = j.get_ref<const nl::json::array_t&>();
                PyObject* list = PyList_New(static_cast<Py_ssize_t>(arr.size()));
                if (list == nullptr)
                {
                    throw py::error_already_set();
                }
                py::object obj = py::reinterpret_steal<py::object>(list);
                Py_ssize_t i = 0;
                for (const auto& item : arr)
                {
                    // PyList_SET_ITEM steals the reference
                    PyList_SET_ITEM(list, i++, from_json(item).release().ptr());
                }
                return obj;
            }
            case nl::json::value_t::object:
            {
                PyObject* dict = PyDict_New();
                if (dict == nullptr)
                {
                    throw py::error_already_set();
                }
                py::object obj = py::reinterpret_steal<py::object>(dict);
                for (const auto& item : j.get_ref<const nl::json::object_t&>())
                {
                    py::object key = detail::new_str(item.first);
                    py::object value = from_json(item.second);
                    if (PyDict_SetItem(dict, key.ptr(), value.ptr()) != 0)
                    {
                        throw py::error_already_set();
                    }
                }
                return obj;
            }
            default:
                throw std::runtime_error("from_json not implemented for this type of json value: " + std::string(j.type_name()));
        }
    }

    inline nl::json to_json(const py::handle& obj)
    {
        std::vector<const PyObject*> refs;
        return detail::to_json_impl(obj.ptr(), refs);
    }

    // Kept for backward compatibility, refs holds the containers currently being converted.
    inline nl::json to_json(const py::handle& obj, std::set<const PyObject*>& refs)
    {
        std::vector<const PyObject*> stack(refs.begin(), refs.end());
        return detail::to_json_impl(obj.ptr(), stack);
    }

}

// nlohmann_json serializers
namespace nlohmann
{
    #define MAKE_NLJSON_SERIALIZER_DESERIALIZER(T)         \
    template <>                                            \
    struct adl_serializer<T>                               \
    {                                                      \
        inline static void to_json(json& j, const T& obj)  \
        {                                                  \
            j = pyjson::to_json(obj);                      \
        }                                                  \
                                                           \
        inline static T from_json(const json& j)           \
        {                                                  \
            return pyjson::from_json(j);                   \
        }                                                  \
    }

    #define MAKE_NLJSON_SERIALIZER_ONLY(T)                 \
    template <>                                            \
    struct adl_serializer<T>                               \
    {                                                      \
        inline static void to_json(json& j, const T& obj)  \
        {                                                  \
            j = pyjson::to_json(obj);                      \
        }                                                  \
    }

    MAKE_NLJSON_SERIALIZER_DESERIALIZER(py::object);

    MAKE_NLJSON_SERIALIZER_DESERIALIZER(py::bool_);
    MAKE_NLJSON_SERIALIZER_DESERIALIZER(py::int_);
    MAKE_NLJSON_SERIALIZER_DESERIALIZER(py::float_);
    MAKE_NLJSON_SERIALIZER_DESERIALIZER(py::str);

    MAKE_NLJSON_SERIALIZER_DESERIALIZER(py::list);
    MAKE_NLJSON_SERIALIZER_DESERIALIZER(py::tuple);
    MAKE_NLJSON_SERIALIZER_DESERIALIZER(py::dict);

    MAKE_NLJSON_SERIALIZER_ONLY(py::handle);
    MAKE_NLJSON_SERIALIZER_ONLY(py::detail::item_accessor);
    MAKE_NLJSON_SERIALIZER_ONLY(py::detail::list_accessor);
    MAKE_NLJSON_SERIALIZER_ONLY(py::detail::tuple_accessor);
    MAKE_NLJSON_SERIALIZER_ONLY(py::detail::sequence_accessor);
    MAKE_NLJSON_SERIALIZER_ONLY(py::detail::str_attr_accessor);
    MAKE_NLJSON_SERIALIZER_ONLY(py::detail::obj_attr_accessor);

    #undef MAKE_NLJSON_SERIALIZER
    #undef MAKE_NLJSON_SERIALIZER_ONLY
}

// pybind11 caster
namespace pybind11
{
    namespace detail
    {
        template <> struct type_caster<nl::json>
        {
        public:
            PYBIND11_TYPE_CASTER(nl::json, _("json"));

            bool load(handle src, bool)
            {
                try
                {
                    value = pyjson::to_json(src);
                    return true;
                }
                catch (...)
                {
                    return false;
                }
            }

            static handle cast(const nl::json& src, return_value_policy /* policy */, handle /* parent */)
            {
                object obj = pyjson::from_json(src);
                return obj.release();
            }
        };
    }
}

#endif
