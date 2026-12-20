#pragma once
#include <concepts>
#include <map>
#include <string>
#include <exception>
#include <memory>
#include <vector>
#include <functional>
#include <new>
#include <hw/utility/Format.hpp>
#include <hw/utility/MemoryAlignment.hpp>
#include <hw/utility/HugePageBuffer.hpp>
#include <hw/type/TypeList.hpp>
#include <hw/assembly/Context.hpp>
#include <hw/assembly/EtherRegistry.hpp>
#include <hw/assembly/EtherStorage.hpp>
#include <hw/assembly/Dispatcher.hpp>
#include <hw/assembly/Component.hpp>
#include <hw/utility/Time.hpp>

namespace hw::assembly {

struct EtherDescription {
  std::string compartmentName;
  std::string etherName;
  bool shared;
  size_t memSize;
  bool usesHugePages;
};

using namespace boost::mp11;

namespace detail {
// Compile-time check that no two Ether types in a type_list share the same
// NameTag, even when their full types (message list / traits) differ.
// Two Ethers sharing a name is a configuration mistake.
template <typename EtherList>
constexpr bool AllEtherNamesUnique() {
  constexpr size_t N = mp_size<EtherList>::value;
  bool unique = true;
  mp_for_each<mp_iota_c<N>>([&](auto i) {
    mp_for_each<mp_iota_c<N>>([&](auto j) {
      if constexpr (decltype(j)::value > decltype(i)::value) {
        using EtherLhs = mp_at_c<EtherList, decltype(i)::value>;
        using EtherRhs = mp_at_c<EtherList, decltype(j)::value>;
        if (EtherLhs::name_tag() == EtherRhs::name_tag()) {
          unique = false;
        }
      }
    });
  });
  return unique;
}
}

template <typename AppContext, typename Ether, typename... Dispatchers>
class Compartment {
public:
  using EtherType      = Ether;
  using DispatcherList = type::type_list<Dispatchers ...>;
  using DispatcherSet  = mp_transform<type::make_unique_ptr_t, typename DispatcherList::tuple_type>;
  static constexpr size_t DISPATCHER_CNT     = mp_size<DispatcherList>::value;
  static constexpr size_t AERON_CLIENT_COUNT = (size_t{0} + ... + (Dispatchers::USING_AERON ? size_t{1} : size_t{0}));
  static_assert(AERON_CLIENT_COUNT < 2, "Only one Dispatcher with Aeron Client is allowed");

  Compartment(AppContext & context, EtherRegistry & registry, Ether & ether)
    : _context(context), _registry(registry), _ether(ether), _name(type::TypeName<decltype(*this)>())
  {
  }
  Compartment(const Compartment &) = delete;
  Compartment & operator = (const Compartment &) = delete;

  void initialize() {
    mp_for_each<mp_iota_c<DISPATCHER_CNT>>( [this] (auto idx) {
      using DispatcherType = mp_at_c<DispatcherList, idx>;
      static_assert(std::is_same_v<EtherType, typename DispatcherType::EtherType>, "Ether mismatch");
      // TODO : add api for assigning cores using dispatcher name
      const std::string dispatcherName(type::TypeName<DispatcherType>());
      int core = _context.template getAttribute<int>(dispatcherName, attribute::DISPATCHER_CORE, "-1");
      std::get<idx>(_dispatchers).reset(new DispatcherType(_registry, _context, _ether, core));
    });
  }
  void start() {
    mp_for_each<mp_iota_c<DISPATCHER_CNT>>( [this] (auto idx) {
      std::get<idx>(_dispatchers)->start();
    });
}
  void stop() {
    mp_for_each<mp_iota_c<DISPATCHER_CNT>>( [this] (auto idx) {
      if (auto dispatcher = std::get<idx>(_dispatchers).get(); dispatcher) {
        dispatcher->stop();
      }
    });
  }

  template <typename EtherType>
  std::shared_ptr<EtherType> getEther() {
    return _registry.template get<EtherType>();
  }

private:
  AppContext &    _context;
  EtherRegistry & _registry;
  EtherType &     _ether;
  DispatcherSet   _dispatchers;
  std::string     _name;
};

template <typename AppContext, typename... Compartments>
class Assembly {
  static_assert(std::derived_from<AppContext, Context>, "Application context must be subclass of assembly::Context");
  using CompartmentList = type::type_list<Compartments ...>;
  using CompartmentSet  = mp_transform<type::make_unique_ptr_t, typename CompartmentList::tuple_type>;

  template <typename CompartmentType>
  using GetEtherTypeFromCompartment = typename CompartmentType::EtherType;

  using EtherList     = mp_transform<GetEtherTypeFromCompartment, CompartmentList>;
  using EtherSet      = mp_transform<type::make_shared_ptr_t, typename EtherList::tuple_type>;
  using RealEtherList = mp_remove<EtherList, EtherPlaceholder>;

  static_assert(mp_is_set<RealEtherList>::value, "Ether types must be unique across Compartments");
  static_assert(detail::AllEtherNamesUnique<RealEtherList>(), "Ether NameTags must be unique across Compartments");

  static constexpr size_t COMPARTMENT_CNT    = mp_size<CompartmentList>::value;
  static constexpr size_t AERON_CLIENT_COUNT = (size_t{0} + ... + Compartments::AERON_CLIENT_COUNT);
  static_assert(AERON_CLIENT_COUNT < 2, "Only one Compartment with Aeron Client is allowed");

  static constexpr size_t ETHER_BUFFER_ALIGNMENT = 2 * ALIGNAS;

  // Ethers that manage their own transport declare EXTERNAL_ETHER = true and initialize themselves from the context
  template <typename EtherType>
  static constexpr bool IsExternalEther = requires { requires EtherType::EXTERNAL_ETHER; };

public:
  Assembly(AppContext & context) : _context(context) {
    mp_for_each<mp_iota_c<COMPARTMENT_CNT>>( [this] (auto idx) {
      // instantiate ether
      using EtherType = mp_at_c<EtherList, idx>;
      if constexpr (std::is_constructible_v<EtherType, size_t>) {
        const std::string etherTypeName(type::TypeName<EtherType>());
        const size_t capacity = _context.template getAttribute<size_t>(etherTypeName, attribute::ETHER_CAPACITY, "0");
        // zero keeps the ether's default
        std::get<idx>(_ethers).reset(capacity ? new EtherType(capacity) : new EtherType());
      } else {
        std::get<idx>(_ethers).reset(new EtherType());
      }
      _registry.add(std::get<idx>(_ethers));
      EtherType &ether = *std::get<idx>(_ethers);
      bool usesHugePages = false;
      size_t memSize = ether.requiredMemSize();
      if constexpr (IsExternalEther<EtherType>) {
        // the ether owns its transport (e.g. Aeron); nothing is mapped or allocated here
        ether.initialize(_context);
        memSize = 0;
      }
      else if constexpr (EtherType::SHARED_ETHER) {
        // ether maps its shared memory using the settings from the context
        const std::string etherName(type::TypeName<EtherType>());
        const std::string etherFile = sharedEtherPath(_context, etherName);
        if (auto it = _shmemfiles.find(etherFile); it != _shmemfiles.end()) {
          throw(std::invalid_argument(
              frmt::format("Invalid shared memory path '{}' for ether '{}'; already used by '{}'",
                          etherFile, etherName, it->second)));
        }
        _shmemfiles.emplace(etherFile, etherName);
        ether.initialize(_context);
        usesHugePages = ether.usesHugePages();
      }
      else {
        uint8_t *buffer = nullptr;
        if constexpr (false == std::is_same_v<EtherType, EtherPlaceholder>) {
          static_assert(EtherType::BUFFER_ALIGNMENT == ETHER_BUFFER_ALIGNMENT, "All private Ether buffers must share one alignment");
          // huge pages when available, regular aligned allocation otherwise
          _buffers.push_back(std::make_unique<utility::HugePageBuffer>(ether.requiredMemSize(), ETHER_BUFFER_ALIGNMENT));
          buffer = _buffers.back()->data();
          memSize = _buffers.back()->size();
          usesHugePages = _buffers.back()->hugePages();
        }
        ether.initialize(buffer, ether.requiredMemSize(), true);
      }
      using CompartmentType = mp_at_c<CompartmentList, idx>;
      _etherDescriptions.push_back(EtherDescription{
          std::string(type::TypeName<CompartmentType>()),
          std::string(type::TypeName<EtherType>()),
          EtherType::SHARED_ETHER, memSize, usesHugePages}
      );
      // instantiate compartment
      std::get<idx>(_compartments).reset(new CompartmentType(_context, _registry, ether));
    });
  }

  Assembly(const Assembly &) = delete;
  Assembly & operator = (const Assembly &) = delete;

  void initialize() {
    mp_for_each<mp_iota_c<COMPARTMENT_CNT>>( [this] (auto idx) {
      std::get<idx>(_compartments)->initialize();
    });
  }

  void start() {
    mp_for_each<mp_iota_c<COMPARTMENT_CNT>>( [this] (auto idx) {
      std::get<idx>(_compartments)->start();
    });
  }

  void stop() {
    mp_for_each<mp_iota_c<COMPARTMENT_CNT>>( [this] (auto idx) {
      if (auto compartment = std::get<idx>(_compartments).get(); compartment) {
        compartment->stop();
      }
    });
  }

  ~Assembly() {
    stop();
    _buffers.clear();
  }

  template <typename EtherType>
  std::shared_ptr<EtherType> getEther() {
    constexpr size_t idx = mp_find<EtherList, EtherType>::value;
    static_assert(idx < mp_size<EtherList>::value, "Invalid Ether type");
    return std::get<idx>(_ethers);
  }

  using EtherListCallback = std::function<void(
    const std::string & compartmentName, const std::string & etherName, size_t memSize, bool shared, bool usesHugePages
  )>;

  size_t listEthers(const EtherListCallback &callback) const {
    for (const auto &description : _etherDescriptions) {
      callback(
        description.compartmentName, description.etherName, description.memSize, description.shared, description.usesHugePages
      );
    }
    return _etherDescriptions.size();
  }

private:
  AppContext &                                          _context;
  EtherRegistry                                         _registry;
  EtherSet                                              _ethers;
  CompartmentSet                                        _compartments;
  std::map<std::string, std::string>                    _shmemfiles;
  std::vector<std::unique_ptr<utility::HugePageBuffer>> _buffers;
  std::vector<EtherDescription>                         _etherDescriptions;
};

}
