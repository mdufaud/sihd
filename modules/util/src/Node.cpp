#include <algorithm>

#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/Node.hpp>
#include <sihd/util/Result.hpp>

#ifndef SIHD_NODE_MAX_LINK_RECURSION
# define SIHD_NODE_MAX_LINK_RECURSION 20
#endif

namespace sihd::util
{
using enum ErrorCode;

namespace
{

void add_node_informations(const Node *node, std::string & s, Node::TreeOpts opts);

void add_named_description(const Named *named, std::string & s, const Node::TreeOpts & opts)
{
    if (opts.description)
    {
        std::string desc = named->description();
        if (desc.empty() == false)
            s += fmt::format(" - {}", desc);
    }
}

void add_child_informations(const Node *node,
                            const std::string & name,
                            const Named *child,
                            std::string & s,
                            const Node::TreeOpts & opts,
                            const std::string & indent)
{
    s += fmt::format("{}{}", indent, name);
    const Node *parent = child->parent();
    if (name != child->name())
        s += fmt::format("  => {}", child->full_name());
    else if (parent != node)
        s += fmt::format("  -> {}", child->full_name());

    s += fmt::format(": {}", child->class_name());
    add_named_description(child, s, opts);
    s += "\n";
    const Node *child_node = dynamic_cast<const Node *>(child);
    if (child_node != nullptr)
        add_node_informations(child_node, s, opts);
}

void add_children_informations(const Node *node, std::string & s, Node::TreeOpts & opts, const std::string & indent)
{
    for (const std::string & name : node->children_keys())
    {
        const Named *child = node->get_child(name);
        if (child != nullptr)
            add_child_informations(node, name, child, s, opts, indent);
    }
}

bool is_ancestor(const Named *node, const Named *child)
{
    const Named *parent = child->parent();
    while (parent != nullptr)
    {
        if (parent == node)
            return true;
        parent = parent->parent();
    }
    return false;
}

void add_node_informations(const Node *node, std::string & s, Node::TreeOpts opts)
{
    opts.current_recursion += 1;
    if (opts.max_recursion != 0 && opts.max_recursion == opts.current_recursion)
        return;
    if (node->children().size() == 0)
        return;
    std::string indent(opts.indent, ' ');
    opts.indent += opts.indent_by_iter;
    add_children_informations(node, s, opts, indent);
}

} // namespace

SIHD_LOGGER;

Node::Node(const std::string & name, Node *parent): Named(name, parent) {}

Node::~Node()
{
    this->remove_children();
}

void Node::add_child_unsafe(Named *child, bool ownership)
{
    auto res = this->add_child(child->name(), child, ownership);
    if (!res)
        throw std::invalid_argument(std::move(res).error().message);
}

void Node::_log_add_child_error(const Error & error)
{
    SIHD_LOG(error, "{}", error.message);
}

Result<void> Node::add_child(Named *child, bool ownership)
{
    return this->add_child(child->name(), child, ownership);
}

Result<void> Node::add_child(const std::string & name, Named *child, bool ownership)
{
    if (this->get_child(name) != nullptr)
        return std::unexpected(Error(already_exists, "child '{}' already exists in '{}'", name, this->full_name()));
    if (child == this)
        return std::unexpected(Error(invalid_argument, "'{}' cannot add itself as child", this->full_name()));
    if (is_ancestor(child, this))
        return std::unexpected(Error(invalid_argument,
                                     "'{}' cannot add its ancestor '{}' as child",
                                     this->full_name(),
                                     child->full_name()));
    if (ownership)
    {
        // scanned by pointer only for a child already parented here: it may sit under an alias
        const bool owned = child->parent() == this && std::ranges::any_of(_children_map, [child](const auto & pair) {
                               return pair.second->obj == child && pair.second->ownership;
                           });
        if (owned)
            return std::unexpected(Error(already_exists, "'{}' already owns '{}'", this->full_name(), child->name()));
        if (child->parent() != nullptr && child->parent() != this)
            return std::unexpected(Error(invalid_argument,
                                         "'{}' cannot own '{}' which has parent '{}'",
                                         this->full_name(),
                                         child->full_name(),
                                         child->parent()->full_name()));
    }
    if (!this->on_add_child(name, child))
        return std::unexpected(
            Error(permission_denied, "'{}' refused child '{}' from '{}'", this->full_name(), name, child->name()));
    if (child->parent() == nullptr)
        child->set_parent(this);
    ChildEntry *entry = new ChildEntry();
    entry->name = name;
    entry->obj = child;
    entry->ownership = ownership;
    _children_map[name] = entry;

    _children_keys.push_back(name);
    return {};
}

Node::ChildEntry *Node::_get_child_entry(const Named *child) const
{
    return this->_get_child_entry(child->name());
}

bool Node::has_ownership(const Named *child) const
{
    ChildEntry *entry = this->_get_child_entry(child);
    return entry != nullptr && entry->ownership;
}

bool Node::has_ownership(const std::string & name) const
{
    ChildEntry *entry = this->_get_child_entry(name);
    return entry != nullptr && entry->ownership;
}

bool Node::set_child_ownership(const Named *child, bool ownership)
{
    ChildEntry *entry = this->_get_child_entry(child);
    if (entry != nullptr)
        entry->ownership = ownership;
    return entry != nullptr;
}

bool Node::set_child_ownership(const std::string & name, bool ownership)
{
    ChildEntry *entry = this->_get_child_entry(name);
    if (entry != nullptr)
        entry->ownership = ownership;
    return entry != nullptr;
}

Node::ChildEntry *Node::_get_child_entry(const std::string & name) const
{
    auto it = _children_map.find(name);
    if (it != _children_map.end())
        return it->second;
    return nullptr;
}

bool Node::remove_child(const Named *child)
{
    return this->remove_child(child->name());
}

bool Node::remove_child(const std::string & name)
{
    return this->_remove_child_entry(this->_get_child_entry(name));
}

bool Node::_remove_child_entry(Node::ChildEntry *entry)
{
    if (entry == nullptr)
        return false;
    this->on_remove_child(entry->name, entry->obj);
    if (entry->ownership && entry->obj != nullptr)
    {
        delete entry->obj;
    }
    std::erase(_children_keys, entry->name);
    _children_map.erase(entry->name);
    delete entry;
    return true;
}

void Node::remove_children()
{
    for (const std::string & name : _children_keys)
    {
        ChildEntry *entry = _children_map.at(name);
        this->on_remove_child(entry->name, entry->obj);
        if (entry->ownership && entry->obj != nullptr)
            delete entry->obj;
        delete entry;
    }
    _children_map.clear();
    _children_keys.clear();
}

std::pair<std::string, std::string> Node::parent_path(std::string_view path)
{
    std::pair<std::string, std::string> ret;
    size_t idx = path.find_last_of(Named::separator);
    if (idx == std::string::npos)
    {
        ret.first = path;
        return ret;
    }
    ret.first = path.substr(0, idx);
    ret.second = path.substr(idx + 1, path.length());
    return ret;
}

bool Node::is_link(const std::string & name) const
{
    return _link_map.contains(name);
}

bool Node::add_link(const std::string & link, const std::string & path)
{
    if (_link_map.try_emplace(link, path).second == false)
    {
        SIHD_LOG(warning, "Node: '{}' link '{}' already exists", this->full_name(), link);
        return false;
    }
    _link_keys.push_back(link);
    return true;
}

bool Node::remove_link(const std::string & link)
{
    std::erase(_link_keys, link);
    return _link_map.erase(link) > 0;
}

Named *Node::resolve_link(const std::string & path, size_t recursion)
{
    auto resolved = this->_resolve_link(path, recursion);
    if (!resolved && resolved.error().code == invalid_argument)
        throw std::length_error(resolved.error().message);
    if (SIHD_UNEXPECTED_LOG(resolved))
        return nullptr;
    return *resolved;
}

Result<Named *> Node::_resolve_link(const std::string & path, size_t recursion)
{
    Named *child = this->find(path);
    if (child != nullptr)
        return child;
    if (recursion >= SIHD_NODE_MAX_LINK_RECURSION)
        return std::unexpected(Error(invalid_argument, "maximum link recursion in '{}'", this->full_name()));
    const auto [parent_path, child_name] = this->parent_path(path);
    (void)child_name;
    Named *named = this->find(parent_path);
    if (named != nullptr)
    {
        Node *parent = dynamic_cast<Node *>(named);
        if (parent != nullptr)
        {
            auto resolved = parent->resolve_links(recursion + 1);
            child = this->find(path);
            if (child == nullptr)
                SIHD_UNEXPECTED_RETURN(resolved);
        }
    }
    return child;
}

bool Node::on_check_link(const std::string & name, Named *child)
{
    (void)name;
    (void)child;
    return true;
}

Result<void> Node::on_links_resolved()
{
    return {};
}

bool Node::on_add_child(const std::string & name, Named *child)
{
    (void)name;
    (void)child;
    return true;
}

void Node::on_remove_child(const std::string & name, Named *child)
{
    (void)name;
    (void)child;
}

Result<void> Node::resolve_links(size_t recursion)
{
    Result<void> ret;
    for (const auto & link : _link_keys)
    {
        const auto & path = _link_map.at(link);
        auto resolved = this->_resolve_link(path, recursion);
        if (!resolved)
        {
            ret = std::unexpected(std::move(resolved).error());
            continue;
        }
        Named *child = *resolved;
        if (child == nullptr)
        {
            ret = std::unexpected(
                Error(not_found, "'{}' could not resolve link '{}' => '{}'", this->full_name(), link, path));
        }
        else if (this->on_check_link(link, child))
        {
            auto res = this->add_child(link, child, false);

            // a repeat resolve_links finds the link already a child: same target is a no-op
            if (!res && !(res.error().code == already_exists && this->get_child(link) == child))
            {
                ret = std::unexpected(std::move(res).error());
            }
        }
        else
        {
            ret = std::unexpected(
                Error(permission_denied, "'{}' refused link '{}' => '{}'", this->full_name(), link, path));
        }
    }
    if (!ret)
        return ret;
    return this->on_links_resolved();
}

const std::unordered_map<std::string, Node::ChildEntry *> & Node::children() const
{
    return _children_map;
}

const std::vector<std::string> & Node::children_keys() const
{
    return _children_keys;
}

std::string Node::tree_desc_str() const
{
    TreeOpts opts;
    opts.description = true;
    return this->tree_str(opts);
}

std::string Node::tree_str(TreeOpts opts) const
{
    std::string indent(opts.indent, ' ');
    opts.indent += opts.indent_by_iter;
    opts.current_recursion = 0;

    std::string text = fmt::format("{}{}: {}", indent, this->name(), this->class_name());
    add_named_description(this, text, opts);
    text += "\n";
    add_node_informations(this, text, opts);
    return text;
}

SIHD_REGISTER_FACTORY(Node);

} // namespace sihd::util
