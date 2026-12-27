#ifndef OFX_PROPERTY_SUITE_H
#define OFX_PROPERTY_SUITE_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <sstream> // stringstream
#include <limits> // numeric_limits
#include <atomic>

#include "ofxCore.h" // OfxStatus, OfxPropertySetHandle

// OFX_EXCEPTION_SPEC marks the functions that may throw: noexcept(false), the default of a
// function that isn't a destructor, never a dynamic exception specification (C++ Core
// Guidelines E.30). Hosts use it in their overrides.
#define OFX_EXCEPTION_SPEC noexcept(false)

// OFX_HOSTSUPPORT_NO_SANITIZE_VPTR: no UndefinedBehaviorSanitizer vptr check in
// HandleMagic::verifyMagic() and fromHandle() (below), which the suite functions call on the
// handle a plug-in passed: a member call on something that may not be an object (the bad-handle
// tests pass non-objects on purpose). clang and gcc >= 8 (no_sanitize); nothing elsewhere (MSVC).
#if defined(__has_attribute)
#  if __has_attribute(no_sanitize)
#    define OFX_HOSTSUPPORT_NO_SANITIZE_VPTR __attribute__((no_sanitize("vptr")))
#  endif
#endif
#ifndef OFX_HOSTSUPPORT_NO_SANITIZE_VPTR
#  define OFX_HOSTSUPPORT_NO_SANITIZE_VPTR
#endif

namespace OFX {
  namespace Host {

    /// The magic number of the objects whose address is a handle that the plug-in passes back:
    /// property sets, effects, params, param sets, clips, image memory and interacts. A handle is
    /// an opaque pointer from the plug-in, and the spec requires kOfxStatErrBadHandle for a bad
    /// one ("if the parameter handle was invalid", ofxParam.h; "the clip handle was invalid",
    /// ofxImageEffect.h; and so on): the suite functions get the object through fromHandle(),
    /// which checks the number before anything else is known of the pointer, so verifyMagic()
    /// is not virtual. Each class has its own number, and the class derives from HandleMagic
    /// first, so that the number has the smallest offset. A deleted object isn't detected.
    template <int Magic>
    class HandleMagic {
      const int _magic = Magic;

    public:
      OFX_HOSTSUPPORT_NO_SANITIZE_VPTR bool verifyMagic() const { return _magic == Magic; }

    protected:
      // only a base (C.35)
      HandleMagic() = default;
      ~HandleMagic() = default;
    };

    /// the T of a handle that a plug-in passed, or NULL if the handle is NULL or not a T (its magic
    /// number): the suite functions then return kOfxStatErrBadHandle. T is the class that derives
    /// directly from HandleMagic: for a subclass of it, this would be an unchecked downcast; cast
    /// down afterwards with dynamic_cast (C.146).
    template <class T, class Handle>
    OFX_HOSTSUPPORT_NO_SANITIZE_VPTR inline T *fromHandle(Handle handle)
    {
      T *object = reinterpret_cast<T *>(handle);
      return object && object->verifyMagic() ? object : NULL;
    }

    namespace Property {
      /// simple function to turn a thing into a std string. A double gets enough significant
      /// digits to read back exactly (e.g. DBL_MAX in the plug-in cache): the default precision
      /// of 6 would turn DBL_MAX into 1.79769e+308, which reads back as another value.
      template<class T> inline std::string castToString(T i) {
        std::ostringstream o;
        o.precision(std::numeric_limits<double>::max_digits10);
        o << i;
        return o.str();
      }

      /// simple function to turn a string into an int
      inline int stringToInt(const std::string &s) {
        std::istringstream is(s);
        int number;
        is >> number;
        return number;
      }

      /// simple function to turn a string into a double
      inline double stringToDouble(const std::string &s) {
        std::istringstream is(s);
        double number;
        is >> number;
        return number;
      }
      
      // forward declarations
      class Property; 
      class Set;

      /// exception, representing an OfxStatus
      class Exception {
        OfxStatus _stat;

      public:
        /// ctor
        Exception(OfxStatus stat) : _stat(stat)
        {
        }

        /// get the status
        OfxStatus getStatus() const
        {
          return _stat;
        }
      };

      /// Copy the first n values of a dim-dimensional property computed by a GetHook to the
      /// caller's buffer: propGet*N only gives room for indices 0..n-1. Throws
      /// kOfxStatErrBadIndex if n is not in [0, dim]. For the GetHook overrides of HostSupport
      /// (and of hosts): the image effect, clip and interact instances.
      template<class T>
      inline void copyHookValuesN(T *dst, const T *src, int n, int dim)
      {
        if (n < 0 || n > dim) {
          throw Exception(kOfxStatErrBadIndex);
        }
        for (int i = 0; i < n; ++i) {
          dst[i] = src[i];
        }
      }

      /// type of a property
      enum TypeEnum {
        eNone = -1,
        eInt = 0,
        eDouble = 1,
        eString = 2,
        ePointer = 3
      };

      /// type holder, for integers, used to template up int properties
      struct IntValue { 
        typedef int APIType; ///< C type of the property that is passed across the raw API
        typedef int Type; ///< Type we actually hold and deal with the propery in everything by the raw API
        typedef int ReturnType; ///< type to return from a function call
        static const TypeEnum typeCode = eInt;
        static int kEmpty;
      };

      /// type holder, for doubles, used to template up double properties
      struct DoubleValue { 
        typedef double APIType;
        typedef double Type;
        typedef double ReturnType; ///< type to return from a function call
        static const TypeEnum typeCode = eDouble;
        static double kEmpty;
      };

      /// type holder, for pointers, used to template up pointer properties
      struct PointerValue { 
        typedef void *APIType;
        typedef void *Type;
        typedef void *ReturnType; ///< type to return from a function call
        static const TypeEnum typeCode = ePointer;
        static void *kEmpty;
      };

      /// type holder, for strings, used to template up string properties
      struct StringValue { 
        typedef const char *APIType;
        typedef std::string Type;
        typedef const std::string &ReturnType; ///< type to return from a function call
        static const TypeEnum typeCode = eString;
        static std::string kEmpty;
      };

      /// array representing the names of the various types, in order of TypeEnum
      extern const char *gTypeNames[];

      /// Sits on a property and can override the local property value when a value is being fetched
      /// only one of these can be in any property (as the thing has only a single value).
      class GetHook {
      public :
        /// dtor
        virtual ~GetHook()
        {
        }

        /// We specialise this to do some magic so that it calls get string/int/double/pointer appropriately
        /// this is what is called by the propertytemplate code to fetch values out of a hook.
        template<class T> typename T::ReturnType getProperty(const std::string &name, int index=0) const OFX_EXCEPTION_SPEC;

        /// We specialise this to do some magic so that it calls get int/double/pointer appropriately
        /// this is what is called by the propertytemplate code to fetch values out of a hook.
        template<class T> void getPropertyN(const std::string &name, typename T::APIType *values, int count) const OFX_EXCEPTION_SPEC;

        /// override this to fetch a single value at the given index.
        virtual const std::string& getStringProperty(const std::string &name, int index = 0) const OFX_EXCEPTION_SPEC;
          
        /// override this to fetch a multiple values in a multi-dimension property
        virtual void getStringPropertyN(const std::string &name, const char** values, int count) const OFX_EXCEPTION_SPEC;

        /// override this to fetch a single value at the given index.
        virtual int getIntProperty(const std::string &name, int index = 0) const OFX_EXCEPTION_SPEC;

        /// override this to fetch a multiple values in a multi-dimension property
        virtual void getIntPropertyN(const std::string &name, int *values, int count) const OFX_EXCEPTION_SPEC;

        /// override this to fetch a single value at the given index.
        virtual double getDoubleProperty(const std::string &name, int index = 0) const OFX_EXCEPTION_SPEC;

        /// override this to fetch a multiple values in a multi-dimension property
        virtual void getDoublePropertyN(const std::string &name, double *values, int count) const OFX_EXCEPTION_SPEC;

        /// override this to fetch a single value at the given index.
        virtual void *getPointerProperty(const std::string &name, int index = 0) const OFX_EXCEPTION_SPEC;
        
        /// override this to fetch a multiple values in a multi-dimension property
        virtual void getPointerPropertyN(const std::string &name, void **values, int count) const OFX_EXCEPTION_SPEC;

        /// override this to fetch the dimension size.
        virtual int getDimension(const std::string &name) const OFX_EXCEPTION_SPEC;

        /// override this to handle a reset(). 
        virtual void reset(const std::string &name) OFX_EXCEPTION_SPEC;
      };

      /// Sits on a property and is called when the local property is being set.
      /// It notify or notifyN is called whenever the plugin sets a property
      /// Many of these can sit on a property, as various objects will need to know when a property
      /// has been changed. On notification you should fetch properties with a 'raw' call, rather
      /// than the standard calls, as you may be fetching through a getHook and you won't see
      /// the local value that has been shoved into the property.
      class NotifyHook {
      public :
        /// dtor
        virtual ~NotifyHook() {}

        /// override this to be notified when a property changes
        /// \arg name is the name of the property just set
        /// \arg singleValue is whether setProperty on a single index was call, otherwise N properties were set
        /// \arg indexOrN is the index if single value is true, or the count if singleValue is false
        virtual void notify(const std::string &name, bool singleValue, int indexOrN) OFX_EXCEPTION_SPEC = 0;
      };

      /// base class for all properties
      class Property {
      protected :
        std::string  _name;                     ///< name of this property
        TypeEnum     _type;                     ///< type of this property
        int          _dimension;                ///< the fixed dimension of this property 
        bool         _pluginReadOnly;           ///< set is forbidden through suite: value may still change between get() calls
        std::vector<NotifyHook *> _notifyHooks; ///< hooks to call whenever the property is set
        GetHook                  *_getHook;     ///< if we are not storing props locally, they are stored via fetching from here
        bool         _setByPlugin;              ///< see isSetByPlugin()

        friend class Set;
      public :
        /// ctor
        Property(const std::string &name,
                 TypeEnum type,
                 int dimension = 1,
                 bool pluginReadOnly=false);
            
        /// copy ctor
        Property(const Property &other);

        /// dtor
        virtual ~Property()
        {
        }
        
        /// is it read only?
        bool getPluginReadOnly() const {return _pluginReadOnly; }

        /// change the state of readonlyness
        void setPluginReadOnly(bool v) {_pluginReadOnly = v;}

        /// the value is the plug-in's: its last write was the plug-in's propSet* or propSetN*
        /// through the property suite. A write by the host's C++ (setValue(), setValueN(),
        /// Set::set*Property()) or a reset (reset(), the plug-in's propReset) clears it; a copy
        /// keeps it (a context descriptor, an instance and its copies have their descriptor's).
        /// It tells a value the plug-in chose from the default, e.g. an explicit
        /// kOfxImageEffectPropCPURenderSupported (ImageEffect::canRenderOnCPU()): a host that writes
        /// that value itself (e.g. from its own cache) loses the plug-in's. Not synchronised, as the
        /// values: read it after the plug-in's actions that may write it (describe, instance
        /// changed), e.g. on the main thread or at render time.
        bool isSetByPlugin() const { return _setByPlugin; }

        /// override this to return a clone of the property
        virtual Property *deepCopy() const = 0;
        
        /// get the name of this property
        const std::string &getName() const
        {
          return _name;
        }
        
        /// get the type of this property
        TypeEnum getType() const
        {
          return _type;
        }

        /// add a notify hook
        void addNotifyHook(NotifyHook *hook)
        {
          _notifyHooks.push_back(hook);
        }
        
        /// set the get hook
        void setGetHook(GetHook *hook)
        {
          _getHook = hook;
        }
        
        /// call notify on the contained notify hooks
        void notify(bool single, int indexOrN);

        // get the current dimension of this property
        virtual int getDimension() const = 0;

        /// get the fixed dimension of this property
        int getFixedDimension() const {
          return _dimension;
        }

        /// are we a fixed dim property
        bool isFixedSize() const 
        {
          return _dimension != 0;
        }

        /// reset this property to the default
        virtual void reset() = 0;

        // get a string representing the value of this property at element nth
        virtual std::string getStringValue(int nth) const = 0;
      };
      
      /// this represents a generic property.
      /// template parameter T is the type descriptor of the
      /// type of property to model.  the class holds an internal _value vector which can be used
      /// to store the values.  if set and get hooks are installed, these will be called instead
      /// of using this variable.
      /// Make sure that T::ReturnType is const if appropriate, as no extra qualifiers are applied here.
      template<class T>
      class PropertyTemplate : public Property
      {
      public :
        typedef typename T::Type Type; 
        typedef typename T::ReturnType ReturnType; 
        typedef typename T::APIType APIType;
        
      protected :
        /// this is the present value of the property
        std::vector<Type> _value;

        /// this is the default value of the property
        std::vector<Type> _defaultValue;

      public :
        /// constructor
        PropertyTemplate(const std::string &name,
                         int dimension,
                         bool pluginReadOnly,
                         APIType defaultValue);

        PropertyTemplate(const PropertyTemplate<T> &pt);

        PropertyTemplate<T> *deepCopy() const {
          return new PropertyTemplate(*this);
        }

        virtual ~PropertyTemplate()
        {
        }

        /// get the vector
        const std::vector<Type> &getValues() const
        {
          return _value;
        }

        // get multiple values
        void getValueN(APIType *value, int count) const OFX_EXCEPTION_SPEC;

#ifdef _MSC_VER
#pragma warning( disable : 4181 )
#endif		
        /// get one value
        const ReturnType getValue(int index=0) const OFX_EXCEPTION_SPEC;

        /// get one value, without going through the getHook
        const ReturnType getValueRaw(int index=0) const OFX_EXCEPTION_SPEC;

#ifdef _MSC_VER
#pragma warning( default : 4181 )
#endif				
        // get multiple values, without going through the getHook
        void getValueNRaw(APIType *value, int count) const OFX_EXCEPTION_SPEC;

        /// set one value
        void setValue(const Type &value, int index=0) OFX_EXCEPTION_SPEC;

        /// set multiple values
        void setValueN(const APIType *value, int count) OFX_EXCEPTION_SPEC;

        /// reset 
        void reset() OFX_EXCEPTION_SPEC;
        
        /// get the size of the vector
        int getDimension() const OFX_EXCEPTION_SPEC;
        
        /// return the value as a string
        inline std::string getStringValue(int idx) const {
          return castToString(_value[idx]);
        }
      };


      typedef PropertyTemplate<IntValue>     Int;     /// Our int property
      typedef PropertyTemplate<DoubleValue>  Double;  /// Our double property
      typedef PropertyTemplate<StringValue>  String;  /// Our string property
      typedef PropertyTemplate<PointerValue> Pointer; /// Our pointer property

      /// A class that is used to initialise a property set. Feed in an array of these to
      /// a property and it will construct a bunch of properties. Terminate such an array
      /// with an empty (all zero) set.
      /// What the plug-in-facing property suite does when a plug-in writes
      /// (propSet*, propSetN*, propReset) a property that is read-only for plug-ins
      /// (PropSpec::readonly). Host-side C++ setters are never restricted.
      enum PluginReadOnlyPolicyEnum {
        ePluginReadOnlyEnforce, ///< refuse the write with kOfxStatErrValue (default)
        ePluginReadOnlyWarn,    ///< accept the write, but log it to stderr (once per property name)
        ePluginReadOnlyIgnore   ///< accept the write silently (behaviour before NatronGitHub/openfx#76)
      };

      /// set the policy, e.g. at host startup; applies to all property sets
      void setPluginReadOnlyPolicy(PluginReadOnlyPolicyEnum policy);
      PluginReadOnlyPolicyEnum getPluginReadOnlyPolicy();

      struct PropSpec {
        const char *name;          ///< name of the property 
        TypeEnum type;             ///< type
        int dimension;             ///< fixed dimension of the property, set to zero if variable dimension
        bool readonly;             ///< is the property plug-in read only
        const char *defaultValue;  ///< Default value as a string. Pointers are ignored and always null.
      };
      static const PropSpec propSpecEnd = {0, eNone, 0, false, 0};

      /// A std::map of properties by name
      typedef std::map<std::string, Property *> PropertyMap;


      //................................................................................
      /// Class that holds a set of properties and manipulates them
      /// The 'fetch' methods return a property object.
      /// The 'get' methods return a property value
      ///
      /// A Set is not synchronized: nothing locks its properties or values. propGetString and
      /// propGetStringN give the plug-in a const char* into the std::string that stores the value
      /// (or that a GetHook returns), which setting that value again or destroying the Set
      /// invalidates. The spec makes it valid "until the next OFX API function is called"
      /// (Reference, ofxCoreAPI.rst). So a host must not modify a Set (set a value, add or remove
      /// a property) while a plug-in may read it: during an action that was given its handle, or
      /// while the plug-in's worker threads may still use it.
      class Set : public HandleMagic<0x12082007> { // (Connie's birthday :-)
      protected :
        PropertyMap _props; ///< Our properties.

        /// chained property set, which is read only
        /// these are searched on a get if not found 
        /// on a local search
        Set *_chainedSet;

        /// see hideNeedsSyncingUntilPluginSets()
        std::atomic<bool> _needsSyncingHidden;

        /// hide assignment
        void operator=(const Set &);

        /// set a particular property
        template<class T> void setProperty(const std::string &property, int index, const typename T::Type &value);

        /// set the first N of a particular property
        template<class T> void setPropertyN(const std::string &property, int count, const typename T::APIType *value);

        /// get a particular property
        template<class T> typename T::ReturnType getProperty(const std::string &property, int index)  const;

        /// get the first N of a particular property
        template<class T> void getPropertyN(const std::string &property, int index, typename T::APIType *v)  const;

        /// get a particular property without going through any getHook
        template<class T> typename T::ReturnType getPropertyRaw(const std::string &property, int index)  const;

        /// get a particular property without going through any getHook
        template<class T> void getPropertyRawN(const std::string &property, int count, typename T::APIType *v)  const;

      public :
        /// take an array of of PropSpecs (which must be terminated with an entry in which
        /// ->name is null), and turn these into a Set
        explicit Set(const PropSpec *);

        /// deep copies the property set
        explicit Set(const Set &);

        /// empty ctor
        explicit Set();

        /// destructor
        virtual ~Set();

        /// adds a bunch of properties from PropSpec
        void addProperties(const PropSpec *);
        
        /// add one new property
        void createProperty(const PropSpec &s);

        /// add one new property
        void addProperty(Property *prop);

        /// remove (and delete) a property of this set, if it exists: e.g. a host property that a
        /// host application doesn't have. It doesn't follow the chained set. Don't call it while a
        /// plug-in may hold the property.
        void removeProperty(const std::string &name);

        /// set the chained property set
        void setChainedSet(Set *s) {_chainedSet = s;}

        /// kOfxPropParamSetNeedsSyncing (ofxParam.h) on the param set of an effect instance: "If this
        /// property is not set, the host will always call SyncPrivateData before copying or saving
        /// the effect (as if the property were set to 1 -- but the host will not create or modify the
        /// property)". The effect instance declares it (int X 1, default 0) and hides it from the
        /// plug-in: the property suite's get, getDimension and reset of it fail with
        /// kOfxStatErrUnknown until the plug-in's first propSetInt (index 0) or propSetIntN
        /// (count 1), which shows it. Only an atomic flag changes, never the property map, which
        /// render threads may read meanwhile (CP.2). Only for this property. A copy of the set
        /// copies the flag.
        void hideNeedsSyncingUntilPluginSets() { _needsSyncingHidden.store(true, std::memory_order_release); }

        /// true while kOfxPropParamSetNeedsSyncing is hidden: the plug-in hasn't set it
        bool isNeedsSyncingHidden() const { return _needsSyncingHidden.load(std::memory_order_acquire); }

        /// (the property suite) the plug-in set kOfxPropParamSetNeedsSyncing
        void showNeedsSyncing() { _needsSyncingHidden.store(false, std::memory_order_release); }

        /// grab the internal properties map
        const PropertyMap &getProperties() const
        {
          return _props;
        }

        /// set the get hook for a particular property.  users may need to call particular
        /// specialised versions of this.
        void setGetHook(const std::string &s, GetHook *ghook) const;

        /// add a set hook for a particular property.  users may need to call particular
        /// specialised versions of this.
        void addNotifyHook(const std::string &name, NotifyHook *hook) const;
                
        /// Fetchs a pointer to a property of the given name, following the property chain if the
        /// 'followChain' arg is not false.
        Property *fetchProperty(const std::string &name, bool followChain = false) const;

        /// get property with the particular name and type.  if the property is 
        /// missing or is of the wrong type, return an error status.  if this is a sloppy
        /// property set and the property is missing, a new one will be created of the right
        /// type
        template<class T> bool fetchTypedProperty(const std::string &name, T *&prop, bool followChain = false) const;

        /// retrieve the nameed string property
        String *fetchStringProperty(const std::string &name,  bool followChain = false) const;

        /// retrieve the named double property
        Double *fetchDoubleProperty(const std::string &name,  bool followChain = false) const;

        /// retrieve the named pointer property
        Pointer *fetchPointerProperty(const std::string &name, bool followChain = false) const;

        /// retrieve the named int property
        Int *fetchIntProperty(const std::string &name, bool followChain = false) const;



        /// get a particular int property without fetching via a get hook, useful for notifies
        int getIntPropertyRaw(const std::string &property, int index = 0) const;
        
        /// get a particular double property without fetching via a get hook, useful for notifies
        double getDoublePropertyRaw(const std::string &property, int index = 0) const;

        /// get a particular pointer property without fetching via a get hook, useful for notifies
        void *getPointerPropertyRaw(const std::string &property, int index = 0) const;

        /// get a particular string property without fetching via a get hook, useful for notifies
        const std::string &getStringPropertyRaw(const std::string &property, int index = 0) const;
                
        /// get the value of a particular string property
        const std::string &getStringProperty(const std::string &property, int index = 0) const;
        
        /// get the value of a particular int property
        int getIntProperty(const std::string &property, int index = 0) const;
        
        /// get the first N values of a particular int property
        void getIntPropertyN(const std::string &property,  int *v, int N) const;

        /// get the value of a particular double property
        double getDoubleProperty(const std::string &property, int index = 0) const;

        /// get the first N values of a particular double property
        void getDoublePropertyN(const std::string &property,  double *v, int N) const;

        /// get the value of a particular pointer property
        void *getPointerProperty(const std::string &property, int index = 0) const;



        /// set a particular string property
        void setStringProperty(const std::string &property, const std::string &value, int index = 0);

        /// set a particular int property
        void setIntProperty(const std::string &property, int v, int index = 0);

        /// set the first N values of a particular int property
        void setIntPropertyN(const std::string &property, const int *v, int N);
        
        /// set a particular double property
        void setDoubleProperty(const std::string &property, double v, int index = 0);

        /// set the first N values of a particular double property
        void setDoublePropertyN(const std::string &property, const double *v, int N);

        /// set a particular pointer property
        void setPointerProperty(const std::string &property,  void *v, int index = 0);
        


        /// get the dimension of a particular property
        int getDimension(const std::string &property) const;

        /// is the given string one of the values of a multi-dimensional string prop
        /// this returns a non negative index if it is found, otherwise, -1
        int findStringPropValueIndex(const std::string &propName,
                                     const std::string &propValue) const;


        /// get a handle on this object for passing to the C API
        OfxPropertySetHandle getHandle() const
        {
          return (OfxPropertySetHandle)this;
        }
      };


      /// A notify hook that makes properties of a set follow others: when the plug-in sets or
      /// resets a source property through the property suite (propSet*, propReset), each of its
      /// targets (of the same type and dimension, in the same set) takes its new values, the set
      /// indices only. For the OFX rules "Note that resetting this will also reset
      /// ::kOfxPropShortLabel and ::kOfxPropLongLabel" (ofxCore.h, kOfxPropLabel) and "Setting this
      /// will also reset ::kOfxParamPropDisplayMin" (ofxParam.h, kOfxParamPropMin; Max too). The
      /// host's own C++ sets (Set::set*Property(), setValue()) don't: a host that mirrors its UI
      /// into the properties (e.g. a knob's new range) keeps the targets it has. The targets' own
      /// notify hooks are called. Owned by the object that owns the set, and constructed with it:
      /// a copy of the set has no hooks.
      class LinkedPropertiesHook : public NotifyHook {
      public:
        explicit LinkedPropertiesHook(Set &set) : _set(set) {}
        LinkedPropertiesHook(const LinkedPropertiesHook &) = delete;
        LinkedPropertiesHook &operator=(const LinkedPropertiesHook &) = delete;

        /// target follows source, if the set has both. The hook is added to source's notify hooks
        /// (once): after the hooks added before, before those added after.
        void link(const std::string &source, const std::string &target);

        void notify(const std::string &name, bool single, int indexOrN) OFX_EXCEPTION_SPEC override;

      private:
        Set &_set;
        std::multimap<std::string, std::string> _targets; ///< source -> targets
      };

      /// kOfxPropLabel, kOfxPropShortLabel and kOfxPropLongLabel (ofxCore.h), with the default
      /// name ("Default - the ::kOfxPropName the object was created with", and for the short and
      /// long labels "initially ::kOfxPropName, but will be reset if ::kOfxPropLabel is changed"):
      /// (re)creates them in set (plug-in writable), and links the short and long labels to the
      /// label in hook. Call it before adding other notify hooks to these properties.
      void addLabelProperties(Set &set, const std::string &name, LinkedPropertiesHook &hook);

      /// return the OFX function suite that manages properties
      const void *GetSuite(int version);
    }
  }
}

#endif
